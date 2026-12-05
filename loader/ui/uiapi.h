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

typedef struct CuModSettingOption {
    const char* value;          /* stored text */
    const char* labelEn;
    const char* labelZh;
} CuModSettingOption;

typedef struct CuModSetting {
    const char* key;
    int type;                   /* CU_SETTING_BOOL, CU_SETTING_INT, CU_SETTING_CHOICE or CU_SETTING_TEXT */
    const char* labelEn;
    const char* labelZh;
    const char* hintEn;         /* "" when none */
    const char* hintZh;
    const char* unitsEn;        /* CU_SETTING_INT: shown beside the box; "" when none */
    const char* unitsZh;
    const char* defaultValue;   /* stored text: "true" / "false", an integer, an option's value, the default text */
    int min, max;               /* CU_SETTING_INT; CU_SETTING_TEXT: 0 and the longest text in bytes */
    int optionCount;            /* CU_SETTING_CHOICE: at least 1 */
    const CuModSettingOption* options;
} CuModSetting;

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
    /* 1 when one of the mod's callbacks faulted this session: the loader stopped it (Cubase kept running) and the
       entry's error says where. A reload, or a Cubase restart, runs it again. */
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
} CuUiApi;

#define CU_UI_API_HAS(api, field) \
    ((api)->structSize >= offsetof(CuUiApi, field) + sizeof(((CuUiApi*)0)->field))

#ifdef __cplusplus
}
#endif
