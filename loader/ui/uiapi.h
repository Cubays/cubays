/*
 * Loader-internal API for the built-in settings UI module (runtime\ui\ui.dll).
 * Not part of the mod SDK: CuHost::loaderApi() hands it only to the built-in
 * module and returns NULL for every mod.
 *
 * Why a module at all: the core DLL cannot be swapped while Cubase runs (Cubase
 * holds pointers into it: hooks, view factories, controller vtables), but the UI
 * module is loaded like a mod - shadow copy, file watcher, hot reload. The core
 * keeps what Cubase points at; everything that draws a page lives here.
 */
#pragma once
#include <stddef.h>
#include <cubays/cubays.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CU_UI_API_VERSION 1

typedef struct CuModEntry {
    const char* id;
    const char* name;
    const char* version;
    const char* author;
    const char* description;
    const char* error;          /* "" when none */
    int enabled;                /* wanted by the user */
    int compatible;             /* made for this Cubase version */
    int loaded;                 /* native part running */
    int hasDll;
    int hotReload;              /* manifest allows hot reload */
    int usesHooks;              /* installed hooks: reload / unload need a restart */
    int generation;             /* loads so far this session */
} CuModEntry;

/* One entry of a mod's "settings" declaration. Text is given in both languages;
   an empty zh string means "use the English one". */
enum { CU_SETTING_CHOICE = 3 };      /* beside CuSettingType's CU_SETTING_BOOL / CU_SETTING_INT (cubays.h) */
/* Free text (a text-entry). A core older than 0.4.0 skips "text" entries when it parses mod.json, so a newer
   ui.dll never sees this type there. Mods read it with settingGet (the declared default when missing or bad). */
enum { CU_SETTING_TEXT = 4 };
/* mod.json "button" and a "choice" with "liveOptions" (1.3.0; a core that lists them has pressModSetting). Neither has a default.
   The options of a list are what the mod supplied last (cubays.exp.settings), their labels as they are in every language. */
enum { CU_SETTING_BUTTON = 5, CU_SETTING_LIST = 6 };

typedef struct CuModSettingOption {
    const char* value;          /* stored text */
    const char* labelEn;
    const char* labelZh;
} CuModSettingOption;

typedef struct CuModSetting {
    const char* key;
    int type;                   /* CU_SETTING_ BOOL, INT, CHOICE, TEXT, BUTTON or LIST */
    const char* labelEn;
    const char* labelZh;
    const char* hintEn;         /* "" when none */
    const char* hintZh;
    const char* unitsEn;        /* CU_SETTING_INT: shown beside the box; CU_SETTING_LIST: shown while there are no options; "" when none */
    const char* unitsZh;
    const char* defaultValue;   /* stored text: "true" / "false", an integer, an option's value, the default text */
    int min, max;               /* CU_SETTING_INT; CU_SETTING_TEXT: 0 and the longest text in bytes */
    int optionCount;            /* CU_SETTING_CHOICE: at least 1; CU_SETTING_LIST: 0 or more */
    const CuModSettingOption* options;
} CuModSetting;

/* Update check (core 1.0.0). One item is the core (modId NULL) or an installed mod; strings stay valid until the next call. */
enum {
    CU_UPDATE_NONE = 0,         /* not checked, no repository, or no update is offered (an uninstall is pending) */
    CU_UPDATE_UP_TO_DATE = 1,
    CU_UPDATE_AVAILABLE = 2,    /* `version` is the newest release; canInstall: Cubays can install it; error: why not / why the last try failed */
    CU_UPDATE_WORKING = 3,      /* downloading / installing it */
    CU_UPDATE_INSTALLED = 4,    /* a mod installed this session (`version`); restart: it runs after a Cubase restart */
    CU_UPDATE_SETUP_STARTED = 5,/* the core: its setup was started (`version` = the release); not installed yet, the user may cancel it */
    CU_UPDATE_STAGED = 6        /* a mod: the automatic install staged `version`; it goes in at the next Cubase start */
};
typedef struct CuUpdateItem {
    int state;
    int canInstall;
    int restart;
    const char* version;
    const char* error;          /* "" when none */
} CuUpdateItem;
typedef struct CuUpdateStatus {
    int checking;               /* a check is running */
    int working;                /* an update is downloading / installing */
    int checked;                /* a check finished this session; the rest is its answer */
    int reached;                /* GitHub answered */
    int available;              /* items with an update available now */
    int failed;                 /* items the check could not judge */
    int64_t checkedAt;          /* unix seconds */
    int64_t retryAt;            /* the rate limit: unix seconds GitHub takes requests again; 0 = none */
    const char* error;          /* the first problem, "" when none */
} CuUpdateStatus;

/* Update settings (core 1.0.0): Settings > Mods > Cubays. */
enum { CU_UPDATE_MODE_OFF = 0, CU_UPDATE_MODE_NOTIFY = 1, CU_UPDATE_MODE_INSTALL = 2 };    /* the automatic check; install = mods only */
enum { CU_UPDATE_TARGET_LATEST = 0, CU_UPDATE_TARGET_FIXES = 1 };                          /* what the install mode takes */
enum { CU_UPDATE_EVERY_START = 0, CU_UPDATE_DAILY = 1, CU_UPDATE_WEEKLY = 2 };             /* how often the check runs at start */
/* The version choice of the core (modId NULL) or a mod: the repo's releases, newest first. Strings stay valid until the next call. */
enum {
    CU_VERSIONS_NONE = 0,       /* not asked for */
    CU_VERSIONS_LOADING = 1,
    CU_VERSIONS_READY = 2,      /* `count` rows */
    CU_VERSIONS_FAILED = 3,     /* `error` says why */
    CU_VERSIONS_UNAVAILABLE = 4 /* no choice for this one (a mod with no repository) */
};
enum { CU_VERSION_OK = 0, CU_VERSION_NEEDS_NEWER_CORE = 1, CU_VERSION_NO_PACKAGE = 2 };   /* not OK: shown disabled */
typedef struct CuVersionList {
    int state;
    int count;
    const char* error;          /* FAILED: why; "" otherwise */
} CuVersionList;
typedef struct CuVersionChoice {
    const char* version;
    int relation;               /* against what is installed (the running core): -1 older, 0 that one, 1 newer */
    int why;                    /* CU_VERSION_OK, or why it cannot be installed */
    const char* minCubays;      /* NEEDS_NEWER_CORE: the Cubays version it needs */
} CuVersionChoice;

typedef struct CuUiApi {
    uint32_t version;
    uint32_t structSize;

    /* --- installed mods (built-in modules excluded) ------------------------ */
    int  (*modCount)(void);
    /* Strings stay valid until the mod list changes (load, unload, install, refresh). */
    int  (*modAt)(int index, CuModEntry* out);
    /* Queued by the loader and run outside every mod callback (loading and
       unloading must never happen under a module's own frame), so they are safe
       to call from a widget callback. When done, the page's sync is called. A
       failed reload leaves its reason in the entry's error. */
    void (*setModEnabled)(const char* id, int on);              /* persists + loads / unloads */
    void (*reloadMod)(const char* id);
    void (*installFromDialog)(void);                            /* file dialog + install */
    void (*openModsFolder)(void);
    void (*openLog)(void);
    int  (*internalsReady)(void);       /* every required Cubase internal resolved */

    /* --- Settings -> Mods page ----------------------------------------------- */
    /* create: builds the page view each time the page opens (NULL = fall back to
       the loader's own page). sync: the mod list changed while a page may be open.
       Pass NULLs to withdraw (the loader also withdraws it when the module unloads). */
    void (*setSettingsPage)(const CuHost* self, CuView (*create)(void* user), void (*sync)(void* user), void* user);

    /* --- added after the first release: check structSize before use ---------- */
    /* The page on screen is out of date (rows or texts changed): the loader calls
       create again and swaps the new view in, in every open Settings dialog (queued,
       never inside this call). Returns 0 when it cannot (no swappable page open):
       tell the user to reopen Settings instead. A newly loaded build of this module
       replaces an open page by itself. */
    int  (*refreshSettingsPage)(void);

    /* --- per-mod settings (mod.json "settings"; check structSize before use) --- */
    /* The declaration is read from the mod's mod.json; bad entries are skipped and
       logged by the loader. Strings stay valid until the next modSettingCount call. */
    int  (*modSettingCount)(const char* modId);
    int  (*modSettingAt)(const char* modId, int index, CuModSetting* out);
    /* The mod's own settings\<modId>.json, the file its settingGet / settingSet use. */
    int  (*modSettingGet)(const char* modId, const char* key, char* buf, int cap);   /* -1 = not stored */
    void (*modSettingSet)(const char* modId, const char* key, const char* value);
    /* Ranged integer value (value-box, radio-group); the SDK's on/off values stay 0/1. */
    int  (*valueAddInt)(CuController c, int tag, const char* name, int min, int max);
    int  (*valueGetInt)(CuController c, int tag);
    void (*valueSetInt)(CuController c, int tag, int v);

    /* --- restart notice (check structSize before use) --------------------------- */
    /* 1 when something changed on disk that applies only after a Cubase restart: with modId
       NULL, the installed core (or this module) differs from the running one; with a mod id,
       that mod cannot reload and its files changed or went. The loader refreshes the page
       when this changes. */
    int  (*restartPending)(const char* modId);

    /* --- fault isolation (check structSize before use) ------------------------------ */
    /* 0 = running/normal; 1 = one of the mod's callbacks faulted this session (stopped, Cubase kept running, entry's
       error says where); 2 = stopped for this session after a fault inside Cubase while it had a dialog open (Cubase's
       own fault, not the mod's; Cubase entered unstable mode); 3 = same, on a Cubase build without unstable-mode
       signatures (fault passed on); 4 = stopped after a Cubays core fault cut its callback short (Cubays' fault, not
       the mod's). A reload, or a Cubase restart, runs it again. */
    int  (*modFaulted)(const char* modId);
    /* The first fault the loader core took in its own frames this session ("" when none): the core keeps running
       degraded (that frame did not finish). UTF-8, valid until the next call. */
    const char* (*coreFault)(void);

    /* --- Multi-zone placement (check CU_UI_API_HAS before use) --------------- */
    /* Reports the zones `id` supports and its current active/preferred zone
       (CuZone bitmasks). Returns 1 if the mod exists, 0 otherwise. */
    int  (*modZoneInfo)(const char* id, uint32_t* supportedZones, uint32_t* activeZone);
    /* Persists the user's zone choice (one CuZone bit the mod supports) and moves
       the mod's tabs live (queued by the loader; sync follows). */
    void (*setModZone)(const char* id, uint32_t zone);

    /* --- Text settings (check CU_UI_API_HAS before use) -------------------------- */
    /* Sets a text value added with CuHost::valueAddText (text-entry) as Cubase's own
       Binding::StringValue does: the control shows it and the controller's onValue
       runs. UTF-8. */
    void (*valueSetText)(CuController c, int tag, const char* utf8);

    /* --- Per-project data (0.9.0; check CU_UI_API_HAS before use) ------------------ */
    /* What the mod has stored with projectDataSet: bit 0 = data for the active project (either place), bit 1 = "clear
       for all projects" would remove something. 0 = none, or no project. `project` (cap bytes, may be NULL) gets the
       active project's name, UTF-8 ("" = none). */
    int  (*modProjectData)(const char* modId, char* project, int cap);
    /* Deletes the mod's data for the active project (allProjects 0; `expectProject` = the name the user was asked about:
       nothing is cleared when another project is active by now) or for every project this computer knows (1: the
       local records, and the shared data in those projects' folders). The mod hears CU_EVENT_PROJECT_DATA_CLEARED.
       Ask the user first (cubaseAsk). 1 = cleared, 0 = nothing to clear, -1 = Cubase is saving, -2 = some files could
       not be changed (logged), -3 = the active project changed. */
    int  (*clearModProjectData)(const char* modId, int allProjects, const char* expectProject);
    /* Cubase's own question box (modal, UI thread). UTF-8. 1 = the first button, 2 = the second, 0 = closed without a
       button (Esc, the title bar's X), -1 = not available on this Cubase build. Act only on the button you asked for. */
    int  (*cubaseAsk)(const char* text, const char* first, const char* second);

    /* --- Mods tab gear (0.9.0; check CU_UI_API_HAS before use) ----------------------- */
    /* `focus` shows one mod's section on the page (expanded, the list narrowed to it); the loader calls it on the UI
       thread right after it opened Settings at the Mods page for that mod (the gear in Lower Zone > Cubays > Mods). The
       page may not be built yet: keep the id and apply it when it is. NULL withdraws it (so does setSettingsPage). */
    void (*setSettingsFocus)(const CuHost* self, void (*focus)(void* user, const char* modId), void* user);

    /* --- crash guard and safe mode (check CU_UI_API_HAS before use) ------------------ */
    /* Why this session runs without mods (no mod but this module loads): 0 not in safe mode, 1 Shift+C held at start,
       2 CUBAYS_SAFE=1 (the "Cubase (Cubays safe mode)" shortcut), 3 chosen in the crash guard prompt, 4 Cubase did
       not close normally twice in a row and the prompt was not answered. */
    int (*safeMode)(void);
    /* "" unless the mod is on mods.json "crashed": it was running when Cubase ended unexpectedly, and it stays off
       until it is switched on again (setModEnabled). Then the local date it went there, "YYYY-MM-DD HH:MM". */
    const char* (*modCrashed)(const char* modId);

    /* --- core version and developer switch (check CU_UI_API_HAS before use) ---------- */
    /* The running core's version string (e.g. "0.17.1"), UTF-8, static lifetime. */
    const char* (*coreVersion)(void);
    /* 1 when developer mode is on (style.json "developer": true or CUBAYS_DEV=1). */
    int (*developerMode)(void);

    /* --- Cubays settings, the Mods zone tab, uninstall (0.20.0; check CU_UI_API_HAS before use) ------------------ */
    /* setSettingsPage for one surface: CU_UI_SURFACE_SETTINGS (Settings > Mods, the same as setSettingsPage) or
       CU_UI_SURFACE_ZONE (Cubays' own Mods tab in the Lower Zone). Give each surface its own controller: the pages are
       on screen together. NULL create withdraws that surface. */
    void (*setPageProviderFor)(const CuHost* self, int surface, CuView (*create)(void* user), void (*sync)(void* user),
                               void* user);
    int  (*refreshPageFor)(int surface);        /* refreshSettingsPage for one surface */
    /* Where Cubays' own Mods tab shows: CU_ZONE_LOWER, or 0 = hidden. setModsTabZone stores the choice in cubays.json
       and moves the tab (queued; sync follows). Only CU_ZONE_LOWER and 0 are taken in this version. */
    uint32_t (*modsTabZone)(void);
    void (*setModsTabZone)(uint32_t zone);
    /* Uninstalls a mod (the user was asked first). UI thread. Queued: the core runs it as its own task, outside every mod
       callback (it unloads the mod), and shows the result boxes itself (a file in use, nothing done); returns
       CU_UNINSTALL_QUEUED, or CU_UNINSTALL_UNKNOWN for no such mod. flags: CU_UNINSTALL_DELETE_SETTINGS also deletes its
       settings\<id>.json, CU_UNINSTALL_DELETE_KEYS its kept key command
       bindings (each when its files really go); CU_UNINSTALL_CLEAR_DATA first clears its project data of every project, only once the uninstall
       cannot be refused any more (when the clear does not complete, nothing is uninstalled). sync follows. */
    int  (*uninstallMod)(const char* modId, int flags);
    /* 1 when the mod was uninstalled but keeps running until Cubase restarts (its files go then). */
    int  (*modUninstallPending)(const char* modId);
    /* What the mod keeps across a reinstall, as bits: 1 its settings\<id>.json exists, 2 Cubays keeps key command bindings for it
       (0 = nothing; a caller that only tests for non-zero still gets a settings question). Each has its own uninstall question. */
    int  (*modSettingsStored)(const char* modId);

    /* --- Update check and changelog viewer (1.0.0; check CU_UI_API_HAS before use) ---------------------------- */
    /* Every call is UI-thread only; the actions are queued (they run outside the widget callback) and the pages' sync runs
       when the state changed. modId NULL = Cubays itself. */
    int  (*updateStatus)(CuUpdateStatus* out);
    int  (*updateItem)(const char* modId, CuUpdateItem* out);
    void (*checkForUpdates)(void);                  /* the Check for updates button */
    void (*installUpdate)(const char* modId);       /* the Install button: download, check the .sha256, install (the core: start its setup) */
    /* The changelog view of the core or a mod, in Cubase's language, newest first, with the sections of an available update on
       top: one line per row, "<kind><text>\n" with kind V = a version that is installed (heading), N = a version that is not
       installed (heading), G = a group, I = an entry, T = free text. Empty when there is nothing to show. */
    const char* (*changelog)(const char* modId);
    int  (*autoUpdateCheck)(void);                  /* 1 unless the update mode is off; the switch of the first 1.0.0 builds */
    void (*setAutoUpdateCheck)(int on);             /* on: Notify only when it was off; off: Off */

    /* --- Update settings, version choice, download mirrors (1.0.0; check CU_UI_API_HAS before use) -------------------- */
    /* The setters are queued like the other actions (cubays.json is written, sync follows). */
    int  (*updateMode)(void);                       /* CU_UPDATE_MODE_* (the install mode covers mods only) */
    void (*setUpdateMode)(int mode);
    int  (*updateTarget)(void);                     /* CU_UPDATE_TARGET_*: what the install mode may take */
    void (*setUpdateTarget)(int target);
    int  (*updateFrequency)(void);                  /* CU_UPDATE_EVERY_START / DAILY / WEEKLY */
    void (*setUpdateFrequency)(int frequency);
    /* The download mirrors as stored: URL prefixes, one per line (the settings field is one line: spaces separate them there). */
    const char* (*downloadMirrors)(void);
    void (*setDownloadMirrors)(const char* text);
    int  (*versionList)(const char* modId, CuVersionList* out);                 /* the state of the choice, and its rows */
    int  (*versionAt)(const char* modId, int index, CuVersionChoice* out);
    void (*loadVersions)(const char* modId);                                    /* fetch the list (background; sync follows) */
    void (*hideVersions)(const char* modId);
    void (*installVersion)(const char* modId, const char* version);             /* download, check, install; an older one asks first */

    /* --- A mod's own Auto update switch (1.0.0; check CU_UI_API_HAS before use) ------------------------------------ */
    /* 1 (the default) = the install mode may update this mod by itself; 0 = it is only named in the notice. A manual downgrade
       turns it off. The setter is queued like the other actions. */
    int  (*modAutoUpdate)(const char* modId);
    void (*setModAutoUpdate)(const char* modId, int on);

    /* --- A scroll view's position (1.0.0; check CU_UI_API_HAS before use) ------------------------------------------- */
    /* An int value that a scroll view names in vertical-value: the view keeps it at its scroll position (pixels from the top) and
       its range at the farthest the view can scroll, and setting it scrolls the view (cut to the range). valueGetInt and
       valueSetInt read and move it. 0 when added. */
    int  (*valueAddScroll)(CuController c, int tag, const char* name);

    /* --- Queued view updates (1.0.0; check CU_UI_API_HAS before use) ------------------------------------------------- */
    /* A value set from here (a section that opens, a scroll position) reaches the views that bind it at Cubase's next idle, and the
       layout that follows (the rows that open, a scroll view's range) is not there until then. This runs the queued updates now, so
       that a page can be left in its final state within one task. UI thread only. 1 when they ran, 0 when they could not. */
    int  (*flushViewUpdates)(void);

    /* --- A mod's introduction page (1.0.0; check CU_UI_API_HAS before use) ------------------------------------------- */
    /* modIntro: 1 when the mod's folder holds docs\index.html and it lies inside that folder (a docs junction or link that
       points elsewhere does not count): the page offers Introduction for it. openModIntro: opens that file, and only that,
       with the system's handler for .html; the file is looked up again at the call. 1 = handed to the system, 0 = gone or
       not inside the mod folder (nothing was started), -1 = the system could not start it. UI thread. */
    int  (*modIntro)(const char* modId);
    int  (*openModIntro)(const char* modId);

    /* --- Restore defaults (1.2.0; check CU_UI_API_HAS before use) ------------------------------------------------------ */
    /* The user was asked first (cubaseAsk). UI thread. restoreModSettings takes every setting the mod declares in mod.json "settings"
       out of its settings\<modId>.json, so each reads as its declared default again (and follows a later change of the default); what
       the mod keeps under other keys stays, and so do its key commands and project data. The mod's settingSubscribe callbacks hear of
       each setting whose value changed, as for a change on the page, and the pages' sync follows. 1 = restored, 0 = none of them was
       stored, -1 = the file cannot be read or written (left as it was; logged), -2 = no such mod. */
    int  (*restoreModSettings)(const char* modId);
    /* The same for Cubays' own section (Mods tab, automatic updates, install target, frequency, download mirrors; not a mod's Auto
       update switch, which is on the mod's row): 1, 0 or -1 as above. The Mods tab comes back where the default puts it. */
    int  (*restoreCubaysSettings)(void);
    /* 1 when Cubays' own section shows the defaults throughout (what Restore defaults would leave unchanged). */
    int  (*cubaysSettingsAtDefault)(void);

    /* --- A mod's own button (1.3.0; check CU_UI_API_HAS before use) ----------------------------------------------------- */
    /* A CU_SETTING_BUTTON was clicked: the mod's settingSubscribe callbacks run with its key, queued. 1 = started, 0 = not: the mod
       is not running or does not listen, or a click of this mod is still being handled. Call it inside the click, not from queued
       work, which stands still while the mod has a dialog open (settinglist.h clickButton). UI thread. */
    int  (*pressModSetting)(const char* modId, const char* key);
} CuUiApi;

enum { CU_UI_SURFACE_SETTINGS = 0, CU_UI_SURFACE_ZONE = 1 };
enum { CU_UNINSTALL_DELETE_SETTINGS = 1, CU_UNINSTALL_CLEAR_DATA = 2, CU_UNINSTALL_DELETE_KEYS = 4 };
/* uninstallMod results (the call itself returns only QUEUED or UNKNOWN; the rest is what the core's task found, logged) */
enum {
    CU_UNINSTALL_QUEUED = 4,        /* accepted: the core runs it next */
    CU_UNINSTALL_REMOVED = 1,       /* gone: unloaded, folder deleted */
    CU_UNINSTALL_PENDING = 2,       /* it has hooks or patches in Cubase: runs until the restart, its folder goes then */
    CU_UNINSTALL_IN_USE = 3,        /* off now, but a file in its folder is in use: the folder goes at the next start */
    CU_UNINSTALL_BUSY = -1,         /* an install or uninstall is running, or a mod callback: nothing changed */
    CU_UNINSTALL_UNKNOWN = 0        /* no such mod */
};

#define CU_UI_API_HAS(api, field) \
    ((api)->structSize >= offsetof(CuUiApi, field) + sizeof(((CuUiApi*)0)->field))

#ifdef __cplusplus
}
#endif
