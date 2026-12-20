#include "host.h"
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include "canvas.h"
#include "childview.h"
#include "json.h"
#include "log.h"
#include "runtime.h"
#include "style.h"

namespace preview {

struct PreviewHost::HostTable {
    CuHost h{};
    uint32_t magic = 0x50524556; // 'PREV'
    std::string id;
    std::wstring dir;
    uint64_t gen = 0;
    bool valid = false;
};

PreviewHost* PreviewHost::instance_ = nullptr;

namespace {

cucu::Canvas* C(CuCanvas c) { return reinterpret_cast<cucu::Canvas*>(c); }

int copyStr(const std::string& src, char* buf, int cap)
{
    if (buf && cap > 0) {
        size_t n = std::min<size_t>(src.size(), (size_t)cap - 1);
        if (n < src.size()) while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) --n;
        memcpy(buf, src.data(), n);
        buf[n] = 0;
    }
    return (int)src.size();
}

ParamState* findParam(InsertState* ins, uint32_t id)
{
    if (!ins) return nullptr;
    for (auto& p : ins->params) if (p.id == id) return &p;
    return nullptr;
}

} // namespace

PreviewHost::PreviewHost()
{
    instance_ = this;
    InitializeCriticalSection(&postCs_);
    setModExitWake([] {
        if (!instance_ || !instance_->postTarget_) return;
        bool hasWork = instance_->hasPendingScene_;
        EnterCriticalSection(&instance_->postCs_);
        hasWork = hasWork || !instance_->postQueue_.empty() || !instance_->pendingEvents_.empty();
        LeaveCriticalSection(&instance_->postCs_);
        if (hasWork) PostMessageW(instance_->postTarget_, instance_->postMsg_, 0, 0);
    });
}

PreviewHost::~PreviewHost()
{
    setModExitWake(nullptr);
    beginExit();
    freeModule();
    DeleteCriticalSection(&postCs_);
    if (instance_ == this) instance_ = nullptr;
}

// Handles for `next`. A scene carries no identity, so the committed scene's handles are kept the way
// the core keeps them: the track while one stays present (a rename is not a new track), an insert
// while its name is still there (same slot first, so a moved insert keeps its handle too).
void PreviewHost::assignHandles(const Scene& next, bool keep, CuTrack& track, std::vector<CuInsert>& inserts)
{
    bool sameTrack = keep && next.track.present && scene_.track.present;
    track = !next.track.present ? nullptr : sameTrack ? trackHandle_ : reinterpret_cast<CuTrack>(nextTrackId_++);
    inserts.assign(next.track.inserts.size(), nullptr);
    if (sameTrack) {
        const auto& prev = scene_.track.inserts;
        std::vector<bool> taken(prev.size(), false);
        for (int pass = 0; pass < 2; ++pass) {
            for (size_t i = 0; i < inserts.size(); ++i) {
                if (inserts[i]) continue;
                for (size_t j = 0; j < prev.size() && j < insertHandles_.size(); ++j) {
                    if (taken[j] || prev[j].name != next.track.inserts[i].name) continue;
                    if (pass == 0 && prev[j].slot != next.track.inserts[i].slot) continue;
                    inserts[i] = insertHandles_[j];
                    taken[j] = true;
                    break;
                }
            }
        }
    }
    for (auto& h : inserts)
        if (!h) h = reinterpret_cast<CuInsert>(nextInsertId_++);
}

void PreviewHost::setScene(const Scene& s)
{
    hasPendingScene_ = false;
    pendingActive_.clear();
    pendingBypassed_.clear();
    CuTrack track = nullptr;
    std::vector<CuInsert> inserts;
    assignHandles(s, /*keep=*/false, track, inserts);
    scene_ = s;
    trackHandle_ = track;
    insertHandles_ = std::move(inserts);
}

void PreviewHost::stageScene(const Scene& s)
{
    pendingScene_ = s;
    assignHandles(pendingScene_, /*keep=*/true, pendingTrackHandle_, pendingInsertHandles_);
    hasPendingScene_ = true;
    if (postTarget_ && !cucu::inModCall()) PostMessageW(postTarget_, postMsg_, 0, 0);
}

void PreviewHost::setPostTarget(HWND hwnd, UINT msg)
{
    postTarget_ = hwnd;
    postMsg_ = msg;
    if (postTarget_ && !cucu::inModCall()) {
        bool hasWork = hasPendingScene_;
        EnterCriticalSection(&postCs_);
        hasWork = hasWork || !postQueue_.empty() || !pendingEvents_.empty();
        LeaveCriticalSection(&postCs_);
        if (hasWork) PostMessageW(postTarget_, postMsg_, 0, 0);
    }
}

void PreviewHost::commitStagedScene()
{
    if (!hasPendingScene_) return;
    // Close the mock embeds whose insert the staged scene removes, replaces or moves to another slot, matching the core:
    // the callback runs before the scene advances, so the reads still list the insert (committed state) while live
    // calls on it do nothing (ending_), as does everything else the stage has already removed.
    std::vector<CuEmbed> gone;
    for (const auto& em : embeds_) {
        auto next = std::find(pendingInsertHandles_.begin(), pendingInsertHandles_.end(), em.insert);
        auto prev = std::find(insertHandles_.begin(), insertHandles_.end(), em.insert);
        bool moved = next != pendingInsertHandles_.end() && prev != insertHandles_.end() &&
                     pendingScene_.track.inserts[next - pendingInsertHandles_.begin()].slot !=
                         scene_.track.inserts[prev - insertHandles_.begin()].slot;
        if (next == pendingInsertHandles_.end() || moved) {
            gone.push_back(em.handle);
            ending_.insert(em.insert);
        }
    }
    for (CuEmbed h : gone) {
        auto it = std::find_if(embeds_.begin(), embeds_.end(), [h](const MockEmbed& e) { return e.handle == h; });
        if (it == embeds_.end()) continue;   // an earlier callback closed it already
        MockEmbed em = *it;
        embeds_.erase(it);
        if (em.onEvent && module_) {
            CuEmbedInfo info{};
            info.insert = em.insert;
            info.canvas = em.canvas;
            info.width = em.w;
            info.height = em.h;
            info.canResize = em.canResize ? 1 : 0;
            info.visible = 0;
            cucu::ModCall mc(&modId_);
            em.onEvent(em.user, em.handle, CU_EMBED_CLOSED_INSERT_GONE, &info);
        }
    }
    if (!hasPendingScene_) { ending_.clear(); return; }   // the callback replaced the stage (setScene): nothing left to commit
    hasPendingScene_ = false;
    bool trackChanged = pendingTrackHandle_ != trackHandle_;
    // The core reads the track name only at track / project events: a rename keeps the old one.
    if (!trackChanged && pendingScene_.track.present) pendingScene_.track.name = scene_.track.name;
    scene_ = std::move(pendingScene_);
    trackHandle_ = pendingTrackHandle_;
    insertHandles_ = std::move(pendingInsertHandles_);
    // Setter calls made before this commit still apply to the inserts that survive it.
    commitPendingInserts();
    ending_.clear();

    if (module_) notifyEvent(trackChanged ? CU_EVENT_ACTIVE_TRACK_CHANGED : CU_EVENT_INSERTS_CHANGED);
}

bool PreviewHost::commitPendingInserts()
{
    bool changed = false;
    for (const auto& [h, val] : pendingActive_) {
        if (InsertState* ins = findInsert(h)) {
            if (ins->active != val) { ins->active = val; changed = true; }
        }
    }
    for (const auto& [h, val] : pendingBypassed_) {
        if (InsertState* ins = findInsert(h)) {
            if (ins->bypassed != val) { ins->bypassed = val; changed = true; }
        }
    }
    pendingActive_.clear();
    pendingBypassed_.clear();
    return changed;
}

TrackState* PreviewHost::findTrack(CuTrack t)
{
    if (!t || !scene_.track.present || t != trackHandle_) return nullptr;
    return &scene_.track;
}

InsertState* PreviewHost::findInsert(CuInsert i)
{
    if (!i || !scene_.track.present) return nullptr;
    for (size_t idx = 0; idx < insertHandles_.size() && idx < scene_.track.inserts.size(); ++idx)
        if (insertHandles_[idx] == i) return &scene_.track.inserts[idx];
    return nullptr;
}

// Class 2 (live-validated) calls: like the core, reject a track / insert a staged scene removes
// at once, before its event. Class 1 reads use findTrack / findInsert (committed scene).
TrackState* PreviewHost::liveTrack(CuTrack t)
{
    return (!hasPendingScene_ || t == pendingTrackHandle_) ? findTrack(t) : nullptr;
}

InsertState* PreviewHost::liveInsert(CuInsert i)
{
    if (ending_.count(i)) return nullptr;
    bool survives = !hasPendingScene_ ||
                    std::find(pendingInsertHandles_.begin(), pendingInsertHandles_.end(), i) != pendingInsertHandles_.end();
    return survives ? findInsert(i) : nullptr;
}

void PreviewHost::drainPostQueue()
{
    if (cucu::inModCall()) return;
    for (;;) {
        std::vector<PostTask> tasks;
        std::vector<CuEvent> events;
        EnterCriticalSection(&postCs_);
        tasks.swap(postQueue_);
        events.swap(pendingEvents_);
        LeaveCriticalSection(&postCs_);
        if (tasks.empty() && events.empty() && !hasPendingScene_) break;
        for (const auto& t : tasks) {
            if (module_ && t.gen == generation_ && t.fn) {
                cucu::ModCall mc(&modId_);
                t.fn(t.ctx);
            }
        }
        commitStagedScene();
        for (CuEvent ev : events) {
            if (ev == CU_EVENT_INSERTS_CHANGED && !commitPendingInserts()) continue;
            if (module_) notifyEvent(ev);
        }
    }
}

bool PreviewHost::loadMod(const std::wstring& modDir, const std::wstring& shadowDir, std::string& err,
                          bool* sharingViolation)
{
    if (sharingViolation) *sharingViolation = false;

    std::filesystem::path dir(modDir);
    std::wstring manifest = (dir / L"mod.json").wstring();
    std::ifstream f(manifest, std::ios::binary);
    if (!f) {
        err = "cannot open mod.json in " + cucu::narrow(modDir);
        return false;
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    cucu::json::Value v;
    std::string jerr;
    if (!cucu::json::parse(ss.str(), v, jerr)) {
        err = "mod.json parse error: " + jerr;
        return false;
    }

    std::string id = v["id"].str(cucu::narrow(dir.filename().wstring()));
    std::string dllRel = v["dll"].str();
    if (dllRel.empty()) {
        err = "mod.json has no \"dll\" entry";
        return false;
    }
    std::wstring dllWide = cucu::widen(dllRel);
    std::replace(dllWide.begin(), dllWide.end(), L'/', L'\\');
    std::wstring dllPath = (dir / dllWide).lexically_normal().wstring();

    std::filesystem::create_directories(shadowDir);
    uint64_t nextGen = generation_ + 1;
    std::wstring shadow = shadowDir + L"\\" + cucu::widen(id) + L"." + std::to_wstring(GetCurrentProcessId()) +
                          L"." + std::to_wstring(nextGen) + L".dll";
    if (!CopyFileW(dllPath.c_str(), shadow.c_str(), FALSE)) {
        DWORD le = GetLastError();
        if (sharingViolation && (le == ERROR_SHARING_VIOLATION || le == ERROR_LOCK_VIOLATION))
            *sharingViolation = true;
        err = "cannot copy mod DLL (" + std::to_string(le) + "): " + cucu::narrow(dllPath);
        return false;
    }

    DLL_DIRECTORY_COOKIE cookie = AddDllDirectory(modDir.c_str());
    HMODULE mod = LoadLibraryExW(shadow.c_str(), nullptr,
                                 LOAD_LIBRARY_SEARCH_USER_DIRS | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
                                 LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (cookie) RemoveDllDirectory(cookie);
    if (!mod) {
        err = "LoadLibraryExW failed (" + std::to_string(GetLastError()) + ")";
        DeleteFileW(shadow.c_str());
        return false;
    }

    auto mainFn = reinterpret_cast<CuModMainFn>(GetProcAddress(mod, CU_MOD_MAIN_NAME));
    if (!mainFn) {
        err = "mod DLL missing " CU_MOD_MAIN_NAME " export";
        FreeLibrary(mod);
        DeleteFileW(shadow.c_str());
        return false;
    }
    auto exitFn = reinterpret_cast<CuModExitFn>(GetProcAddress(mod, CU_MOD_EXIT_NAME));

    generation_ = nextGen;
    modId_ = id;
    modDir_ = modDir;
    dllPath_ = dllPath;
    manifestPath_ = manifest;
    shadowPath_ = shadow;
    module_ = mod;
    exitFn_ = exitFn;
    hasTab_ = false;
    tabCanvas_ = CuCanvasClass{};
    subs_.clear();

    if (table_) table_->valid = false;
    auto* t = new HostTable();
    t->id = modId_;
    t->dir = modDir_;
    t->gen = generation_;
    t->valid = true;
    table_ = t; // retained for the process lifetime like loader/src/api.cpp

    CuHost& h = t->h;
    memset(&h, 0, sizeof h);
    h.apiVersion = CUBAYS_API_VERSION;
    h.structSize = sizeof(CuHost);
    h.hostVersion = "16.0.5.174";
    h.modId = t->id.c_str();
    h.modDir = t->dir.c_str();

    h.log = apiLog;
    h.postToUi = apiPostToUi;
    h.settingGet = apiSettingGet;
    h.settingSet = apiSettingSet;

    h.zoneTabRegister = apiZoneTabRegister;
    h.zoneTabUnregister = apiZoneTabUnregister;

    h.canvasUser = apiCanvasUser;
    h.canvasSetData = apiCanvasSetData;
    h.canvasData = apiCanvasData;
    h.canvasBounds = apiCanvasBounds;
    h.canvasInvalidate = apiCanvasInvalidate;
    h.canvasCaptureMouse = apiCanvasCapture;
    h.canvasFocus = apiCanvasFocus;
    h.canvasSetCursor = apiCanvasCursor;
    h.styleColor = apiStyleColor;
    h.skinColor = apiSkinColor;
    h.iconGlyph = apiIconGlyph;
    h.drawFillRect = apiDrawFillRect;
    h.drawStrokeRect = apiDrawStrokeRect;
    h.drawLine = apiDrawLine;
    h.drawArc = apiDrawArc;
    h.drawCircle = apiDrawCircle;
    h.drawText = apiDrawText;
    h.drawTextRotated = apiDrawTextRotated;
    h.drawIcon = apiDrawIcon;
    h.measureText = apiMeasureText;
    h.pushClip = apiPushClip;
    h.popClip = apiPopClip;

    h.activeTrack = apiActiveTrack;
    h.trackName = apiTrackName;
    h.insertCount = apiInsertCount;
    h.insertAt = apiInsertAt;
    h.insertSlotIndex = apiInsertSlotIndex;
    h.insertName = apiInsertName;
    h.insertBypassed = apiInsertBypassed;
    h.setInsertBypassed = apiSetInsertBypassed;
    h.insertActive = apiInsertActive;
    h.setInsertActive = apiSetInsertActive;
    h.openInsertEditor = apiOpenInsertEditor;
    h.insertEditController = apiInsertEditController;
    h.paramCount = apiParamCount;
    h.paramInfo = apiParamInfo;
    h.paramGet = apiParamGet;
    h.paramToString = apiParamToString;
    h.paramBeginEdit = apiParamBeginEdit;
    h.paramPerformEdit = apiParamPerformEdit;
    h.paramEndEdit = apiParamEndEdit;
    h.subscribe = apiSubscribe;
    h.unsubscribe = apiUnsubscribe;

    h.uiLanguage = apiUiLanguage;
    h.loaderApi = apiLoaderApi;
    h.insertOpenSelector = apiInsertOpenSelector;
    h.insertEditorShown = apiInsertEditorShown;
    h.showInsertEditor = apiShowInsertEditor;

    h.canvasVisible = apiCanvasVisible;
    h.embedOpen = apiEmbedOpen;
    h.embedClose = apiEmbedClose;
    h.embedSetBounds = apiEmbedSetBounds;
    h.embedSetVisible = apiEmbedSetVisible;
    h.embedGetInfo = apiEmbedGetInfo;
    h.embedCheckSize = apiEmbedCheckSize;
    h.embedResize = apiEmbedResize;
    h.canvasSetVisibilityCallback = apiCanvasSetVisibilityCallback;

    h.insertTopbarState = apiInsertTopbarState;
    h.setInsertReadEnabled = apiSetInsertReadEnabled;
    h.setInsertWriteEnabled = apiSetInsertWriteEnabled;
    h.setInsertAB = apiSetInsertAB;
    h.insertCopyAB = apiInsertCopyAB;
    h.setInsertSidechainActive = apiSetInsertSidechainActive;
    h.insertOpenSidechainSetup = apiInsertOpenSidechainSetup;
    h.insertPresetName = apiInsertPresetName;
    h.insertStepPreset = apiInsertStepPreset;
    h.insertOpenPresetBrowser = apiInsertOpenPresetBrowser;
    h.insertOpenPresetMenu = apiInsertOpenPresetMenu;
    h.insertOpenFunctionsMenu = apiInsertOpenFunctionsMenu;
    h.insertToggleModulations = apiInsertToggleModulations;
    h.insertToggleQuickControls = apiInsertToggleQuickControls;
    h.setInsertQcFocusLock = apiSetInsertQcFocusLock;
    h.insertOpenQcFocusLockMenu = apiInsertOpenQcFocusLockMenu;
    h.insertQcFocusLockedName = apiInsertQcFocusLockedName;

    h.canvasSetTooltip = apiCanvasSetTooltip;
    h.cubaseTranslate = apiCubaseTranslate;

    h.zoneTabRegisterIn = apiZoneTabRegisterIn;
    h.zoneTabUnregisterIn = apiZoneTabUnregisterIn;
    h.canvasZone = apiCanvasZone;

    h.childViewCreate = apiChildViewCreate;
    h.childViewDestroy = cucu::childview::destroy;
    h.childViewSetBounds = cucu::childview::setBounds;
    h.childViewSetVisible = cucu::childview::setVisible;
    h.childViewFocus = cucu::childview::focus;
    h.childViewAttachCanvas = cucu::childview::attachCanvas;
    h.childViewAttachFloat = cucu::childview::attachFloat;

    h.floatWindowCreate = apiFloatWindowCreate;
    h.floatWindowDestroy = cucu::childview::floatDestroy;
    h.floatWindowShow = cucu::childview::floatShow;
    h.floatWindowSetTitle = cucu::childview::floatSetTitle;
    h.floatWindowHwnd = cucu::childview::floatHwnd;
    h.floatWindowSetAlwaysOnTop = cucu::childview::floatSetAlwaysOnTop;

    h.projectDir = apiProjectDir;

    int rc = 0;
    {
        cucu::ModCall mc(&modId_);
        rc = mainFn(&t->h);
    }
    if (rc != 0) {
        err = "CubaysModMain returned " + std::to_string(rc);
        beginExit();
        freeModule();
        return false;
    }
    if (!hasTab_ || !tabCanvas_.paint) {
        err = "mod did not register a canvas zone tab";
        beginExit();
        freeModule();
        return false;
    }
    CU_LOGI("preview: loaded mod '%s' (gen %llu)", modId_.c_str(), (unsigned long long)generation_);
    return true;
}

void PreviewHost::beginExit()
{
    if (!module_) return;
    if (table_) table_->valid = false;
    subs_.clear();
    embeds_.clear();
    if (exitFn_) {
        CuModExitFn fn = exitFn_;
        exitFn_ = nullptr;
        cucu::ModCall mc(&modId_);
        fn();
    }
    cucu::childview::cleanupOwner(modId_);
    hasTab_ = false;
}

void PreviewHost::freeModule()
{
    if (module_) {
        FreeLibrary(module_);
        module_ = nullptr;
    }
    if (!shadowPath_.empty()) {
        DeleteFileW(shadowPath_.c_str());
        shadowPath_.clear();
    }
    EnterCriticalSection(&postCs_);
    postQueue_.clear();
    pendingEvents_.clear();
    LeaveCriticalSection(&postCs_);
    // Nobody is left to announce a staged scene to: apply it, so a reload does not lose the edit.
    if (hasPendingScene_) setScene(pendingScene_);
    pendingActive_.clear();
    pendingBypassed_.clear();
}

void PreviewHost::notifyEvent(CuEvent ev)
{
    auto subs = subs_;
    for (const auto& s : subs) {
        bool still = std::any_of(subs_.begin(), subs_.end(), [&](const Subscription& x) { return x.token == s.token; });
        if (still && s.fn) {
            cucu::ModCall mc(&modId_);
            s.fn(s.user, ev);
        }
    }
}

void PreviewHost::scheduleEvent(CuEvent ev)
{
    EnterCriticalSection(&postCs_);
    if (std::find(pendingEvents_.begin(), pendingEvents_.end(), ev) == pendingEvents_.end())
        pendingEvents_.push_back(ev);
    LeaveCriticalSection(&postCs_);
    if (postTarget_ && !cucu::inModCall()) PostMessageW(postTarget_, postMsg_, 0, 0);
}

void PreviewHost::apiLog(const CuHost* self, CuLogLevel lvl, const char* fmt, ...)
{
    const auto* t = reinterpret_cast<const HostTable*>(self);
    const char* tag = (t && t->magic == 0x50524556) ? t->id.c_str() : "mod";
    int l = (int)lvl;
    if (l < CU_LOG_DEBUG || l > CU_LOG_ERROR) l = CU_LOG_INFO;
    va_list ap;
    va_start(ap, fmt);
    cucu::logWriteV((cucu::Level)l, tag, fmt ? fmt : "", ap);
    va_end(ap);
}

void PreviewHost::apiPostToUi(const CuHost* self, void (*fn)(void*), void* ctx)
{
    if (!instance_ || !fn) return;
    const auto* t = reinterpret_cast<const HostTable*>(self);
    if (!t || t->magic != 0x50524556 || !t->valid) return;
    EnterCriticalSection(&instance_->postCs_);
    instance_->postQueue_.push_back({ t->gen, fn, ctx });
    LeaveCriticalSection(&instance_->postCs_);
    if (instance_->postTarget_) PostMessageW(instance_->postTarget_, instance_->postMsg_, 0, 0);
}

int PreviewHost::apiSettingGet(const CuHost*, const char* key, char* buf, int cap)
{
    if (!instance_ || !key) {
        if (buf && cap > 0) buf[0] = 0;
        return -1;
    }
    auto it = instance_->scene_.settings.find(key);
    if (it == instance_->scene_.settings.end()) {
        if (buf && cap > 0) buf[0] = 0;
        return -1;
    }
    return copyStr(it->second, buf, cap);
}

void PreviewHost::apiSettingSet(const CuHost*, const char* key, const char* value)
{
    if (!instance_ || !key) return;
    instance_->scene_.settings[key] = value ? value : "";
}

int PreviewHost::apiZoneTabRegister(const CuHost* self, const CuZoneTabDesc* desc)
{
    return apiZoneTabRegisterIn(self, CU_ZONE_LOWER, desc);
}

void PreviewHost::apiZoneTabUnregister(const char* id)
{
    apiZoneTabUnregisterIn(id, CU_ZONE_LOWER | CU_ZONE_RIGHT);
}

int PreviewHost::apiZoneTabRegisterIn(const CuHost*, uint32_t zones, const CuZoneTabDesc* desc)
{
    if (!instance_ || !desc || !desc->canvas) return -1;
    // Prefer the descriptor that covers the scene's target zone; fall back to the first canvas tab.
    bool matchesScene = (zones & instance_->scene_.zone) != 0;
    if (instance_->hasTab_ && !matchesScene) return 0;
    instance_->tabId_ = desc->id ? desc->id : "";
    instance_->tabTitle_ = desc->title ? desc->title : L"Preview";
    instance_->tabCanvas_ = *desc->canvas;
    instance_->hasTab_ = true;
    return 0;
}

void PreviewHost::apiZoneTabUnregisterIn(const char* id, uint32_t)
{
    if (!instance_ || !id) return;
    if (instance_->tabId_ == id) instance_->hasTab_ = false;
}

int PreviewHost::apiCanvasZone(CuCanvas c)
{
    if (c && C(c)->binding() && C(c)->binding()->zone) return (int)C(c)->binding()->zone;
    return instance_ ? (int)instance_->scene_.zone : (int)CU_ZONE_LOWER;
}

int PreviewHost::apiProjectDir(char* buf, int cap)
{
    if (!instance_ || instance_->scene_.projectDir.empty()) {
        if (buf && cap > 0) buf[0] = 0;
        return 0;
    }
    return copyStr(instance_->scene_.projectDir, buf, cap);
}

CuChildView PreviewHost::apiChildViewCreate(const CuHost* self, CuCanvas c, const CuChildViewDesc* desc)
{
    const auto* t = reinterpret_cast<const HostTable*>(self);
    std::string owner = (t && t->magic == 0x50524556) ? t->id : "mod";
    return cucu::childview::create(owner, c, desc);
}

CuFloatWindow PreviewHost::apiFloatWindowCreate(const CuHost* self, CuCanvas ownerCanvas, const CuFloatWindowDesc* desc)
{
    const auto* t = reinterpret_cast<const HostTable*>(self);
    std::string owner = (t && t->magic == 0x50524556) ? t->id : "mod";
    return cucu::childview::floatCreate(owner, ownerCanvas, desc);
}

void*    PreviewHost::apiCanvasUser(CuCanvas c) { return c ? C(c)->user() : nullptr; }
void     PreviewHost::apiCanvasSetData(CuCanvas c, void* d) { if (c) C(c)->setData(d); }
void*    PreviewHost::apiCanvasData(CuCanvas c) { return c ? C(c)->data() : nullptr; }
CuRect   PreviewHost::apiCanvasBounds(CuCanvas c) { return c ? C(c)->bounds() : CuRect{}; }
void     PreviewHost::apiCanvasInvalidate(CuCanvas c) { if (c) C(c)->invalidate(); }
void     PreviewHost::apiCanvasCapture(CuCanvas c, int on)
{
    if (instance_ && instance_->virtualInput_) {
        instance_->virtualCaptured_ = (on != 0);
        return;
    }
    if (c) C(c)->captureMouse(on != 0);
}
void     PreviewHost::apiCanvasFocus(CuCanvas c)
{
    if (instance_ && instance_->virtualInput_) {
        instance_->virtualFocused_ = true;
        return;
    }
    if (c) C(c)->focus();
}
void     PreviewHost::apiCanvasCursor(CuCanvas c, int k) { if (c) C(c)->setCursor(k); }
CuColor  PreviewHost::apiStyleColor(CuColorRole r) { return cucu::style::color(r); }
CuColor  PreviewHost::apiSkinColor(const char* n, CuColor f) { return cucu::style::skinColor(n, f); }
uint32_t PreviewHost::apiIconGlyph(const char* n) { return cucu::style::iconGlyph(n); }

void  PreviewHost::apiDrawFillRect(CuCanvas c, CuRect r, CuColor col, float rad) { C(c)->fillRect(r, col, rad); }
void  PreviewHost::apiDrawStrokeRect(CuCanvas c, CuRect r, CuColor col, float rad, float w) { C(c)->strokeRect(r, col, rad, w); }
void  PreviewHost::apiDrawLine(CuCanvas c, CuPoint a, CuPoint b, CuColor col, float w) { C(c)->line(a, b, col, w); }
void  PreviewHost::apiDrawArc(CuCanvas c, CuPoint ctr, float r, float s, float sw, CuColor col, float w) { C(c)->arc(ctr, r, s, sw, col, w); }
void  PreviewHost::apiDrawCircle(CuCanvas c, CuPoint ctr, float r, CuColor col, int f, float w) { C(c)->circle(ctr, r, col, f != 0, w); }
void  PreviewHost::apiDrawText(CuCanvas c, CuRect r, const char* s, CuFontRole f, CuColor col, CuAlign a) { C(c)->text(r, s, f, col, a); }
void  PreviewHost::apiDrawTextRotated(CuCanvas c, CuRect r, const char* s, CuFontRole f, CuColor col) { C(c)->textRotated(r, s, f, col); }
void  PreviewHost::apiDrawIcon(CuCanvas c, CuRect r, uint32_t g, CuColor col, float sz) { C(c)->icon(r, g, col, sz); }
float PreviewHost::apiMeasureText(CuCanvas c, const char* s, CuFontRole f) { return C(c)->measure(s, f); }
void  PreviewHost::apiPushClip(CuCanvas c, CuRect r) { C(c)->pushClip(r); }
void  PreviewHost::apiPopClip(CuCanvas c) { C(c)->popClip(); }

CuTrack PreviewHost::apiActiveTrack(void)
{
    if (!instance_ || !instance_->scene_.track.present) return nullptr;
    return instance_->trackHandle_;
}

int PreviewHost::apiTrackName(CuTrack t, char* buf, int cap)
{
    TrackState* tr = instance_ ? instance_->findTrack(t) : nullptr;
    if (!tr) { if (buf && cap > 0) buf[0] = 0; return 0; }
    return copyStr(tr->name, buf, cap);
}

int PreviewHost::apiInsertCount(CuTrack t)
{
    TrackState* tr = instance_ ? instance_->findTrack(t) : nullptr;
    return tr ? tr->slots : 0;
}

CuInsert PreviewHost::apiInsertAt(CuTrack t, int slot)
{
    TrackState* tr = instance_ ? instance_->findTrack(t) : nullptr;
    if (!tr || slot < 0) return nullptr;
    for (size_t idx = 0; idx < tr->inserts.size() && idx < instance_->insertHandles_.size(); ++idx) {
        if (tr->inserts[idx].slot == slot) return instance_->insertHandles_[idx];
    }
    return nullptr;
}

int PreviewHost::apiInsertSlotIndex(CuInsert i)
{
    InsertState* ins = instance_ ? instance_->findInsert(i) : nullptr;
    return ins ? ins->slot : -1;
}

int PreviewHost::apiInsertName(CuInsert i, char* buf, int cap)
{
    InsertState* ins = instance_ ? instance_->findInsert(i) : nullptr;
    if (!ins) { if (buf && cap > 0) buf[0] = 0; return 0; }
    return copyStr(ins->name, buf, cap);
}

int PreviewHost::apiInsertBypassed(CuInsert i)
{
    InsertState* ins = instance_ ? instance_->findInsert(i) : nullptr;
    return (ins && ins->bypassed) ? 1 : 0;
}

void PreviewHost::apiSetInsertBypassed(CuInsert i, int on)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins) return;
    bool want = (on != 0);
    auto it = instance_->pendingBypassed_.find(i);
    bool effective = (it != instance_->pendingBypassed_.end()) ? it->second : ins->bypassed;
    if (want == effective) return;
    if (want == ins->bypassed) instance_->pendingBypassed_.erase(i);
    else instance_->pendingBypassed_[i] = want;
    instance_->scheduleEvent(CU_EVENT_INSERTS_CHANGED);
}

int PreviewHost::apiInsertActive(CuInsert i)
{
    InsertState* ins = instance_ ? instance_->findInsert(i) : nullptr;
    return (ins && ins->active) ? 1 : 0;
}

void PreviewHost::apiSetInsertActive(CuInsert i, int on)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins) return;
    bool want = (on != 0);
    auto it = instance_->pendingActive_.find(i);
    bool effective = (it != instance_->pendingActive_.end()) ? it->second : ins->active;
    if (want == effective) return;
    if (want == ins->active) instance_->pendingActive_.erase(i);
    else instance_->pendingActive_[i] = want;
    instance_->scheduleEvent(CU_EVENT_INSERTS_CHANGED);
}

void PreviewHost::apiOpenInsertEditor(CuInsert i)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins) return;
    CU_LOGI("preview: openInsertEditor(%s)", ins->name.c_str());
}

void* PreviewHost::apiInsertEditController(CuInsert) { return nullptr; }

int PreviewHost::apiParamCount(CuInsert i)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    return ins ? (int)ins->params.size() : 0;
}

int PreviewHost::apiParamInfo(CuInsert i, int index, CuParamInfo* out)
{
    if (!out) return -1;
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins || index < 0 || index >= (int)ins->params.size()) return -1;
    const auto& p = ins->params[index];
    memset(out, 0, sizeof *out);
    out->id = p.id;
    strncpy_s(out->title, sizeof out->title, p.title.c_str(), _TRUNCATE);
    strncpy_s(out->shortTitle, sizeof out->shortTitle, p.shortTitle.c_str(), _TRUNCATE);
    strncpy_s(out->units, sizeof out->units, p.units.c_str(), _TRUNCATE);
    out->stepCount = p.stepCount;
    out->defaultNormalized = p.defaultNormalized;
    out->flags = p.flags;
    return 0;
}

double PreviewHost::apiParamGet(CuInsert i, uint32_t id)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    ParamState* p = findParam(ins, id);
    return p ? p->value : 0.0;
}

int PreviewHost::apiParamToString(CuInsert i, uint32_t id, double normalized, char* buf, int cap)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins) return copyStr({}, buf, cap);
    ParamState* p = findParam(ins, id);
    if (p && p->hasDisplay && !p->edited) return copyStr(p->display, buf, cap);

    char num[64];
    snprintf(num, sizeof num, "%.3f", normalized);
    std::string text = num;
    if (p && !p->units.empty()) text += " " + p->units;
    return copyStr(text, buf, cap);
}

void PreviewHost::apiParamBeginEdit(CuInsert i, uint32_t id)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins) return;
    CU_LOGD("preview: paramBeginEdit(%s, %u)", ins->name.c_str(), id);
}

void PreviewHost::apiParamPerformEdit(CuInsert i, uint32_t id, double normalized)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    ParamState* p = findParam(ins, id);
    if (!p) return;
    p->value = normalized;
    p->edited = true;
}

void PreviewHost::apiParamEndEdit(CuInsert i, uint32_t id)
{
    // Like the core, ending a gesture is not held back for an insert that is leaving (INSERT_GONE callback).
    InsertState* ins = instance_ ? instance_->findInsert(i) : nullptr;
    if (!ins) return;
    CU_LOGD("preview: paramEndEdit(%s, %u)", ins->name.c_str(), id);
}

int PreviewHost::apiSubscribe(const CuHost*, CuEventFn fn, void* user)
{
    if (!instance_ || !fn) return 0;
    int tok = instance_->nextSubToken_++;
    instance_->subs_.push_back({ tok, fn, user });
    return tok;
}

void PreviewHost::apiUnsubscribe(int token)
{
    if (!instance_ || !token) return;
    auto& v = instance_->subs_;
    v.erase(std::remove_if(v.begin(), v.end(), [&](const Subscription& s) { return s.token == token; }), v.end());
}

const char* PreviewHost::apiUiLanguage(void)
{
    return (instance_ && instance_->scene_.language == "zh") ? "zh" : "en";
}

const void* PreviewHost::apiLoaderApi(const CuHost*, uint32_t) { return nullptr; }

int PreviewHost::apiInsertOpenSelector(CuTrack t, int slot)
{
    TrackState* tr = instance_ ? instance_->liveTrack(t) : nullptr;
    if (!tr || slot < 0 || slot >= tr->slots) return -1;
    CU_LOGI("preview: insertOpenSelector(slot=%d)", slot);
    return 0;
}

int PreviewHost::apiInsertEditorShown(CuInsert i)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    return (ins && ins->editorShown) ? 1 : 0;
}

void PreviewHost::apiShowInsertEditor(CuInsert i, int show)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins) return;
    ins->editorShown = (show != 0);
    CU_LOGI("preview: showInsertEditor(%s, %d)", ins->name.c_str(), show);
}

int PreviewHost::apiCanvasVisible(CuCanvas c)
{
    if (!c) return 0;
    if (instance_ && instance_->virtualInput_) return C(c)->hwnd() != nullptr ? 1 : 0;
    return C(c)->visible() ? 1 : 0;
}

CuEmbed PreviewHost::apiEmbedOpen(const CuHost*, CuCanvas canvas, CuInsert insert,
                                  const CuEmbedDesc* desc, CuEmbedInfo* outInfo)
{
    if (outInfo) memset(outInfo, 0, sizeof *outInfo);
    if (!instance_ || !canvas || !insert) return nullptr;
    InsertState* ins = instance_->liveInsert(insert);
    if (!ins) return nullptr;
    bool wasOpen = ins->editorShown;
    ins->editorShown = false;
    MockEmbed em;
    em.handle = reinterpret_cast<CuEmbed>(instance_->nextEmbedId_++);
    em.canvas = canvas;
    em.insert = insert;
    em.w = ins->embed.width > 0.f ? ins->embed.width : 620.f;
    em.h = ins->embed.height > 0.f ? ins->embed.height : 260.f;
    em.canResize = ins->embed.canResize;
    em.visible = desc ? (desc->visible != 0) : false;
    if (desc) {
        em.vp = desc->viewport;
        em.onEvent = desc->onEvent;
        em.user = desc->user;
    }
    instance_->embeds_.push_back(em);
    if (outInfo) {
        outInfo->insert = insert;
        outInfo->canvas = canvas;
        outInfo->width = em.w;
        outInfo->height = em.h;
        outInfo->canResize = em.canResize ? 1 : 0;
        outInfo->cubaseWindowWasOpen = wasOpen ? 1 : 0;
        outInfo->visible = (em.visible && em.vp.w > 0.f && em.vp.h > 0.f) ? 1 : 0;
    }
    return em.handle;
}

void PreviewHost::apiEmbedClose(CuEmbed e, int reopenCubaseWindow)
{
    if (!instance_ || !e) return;
    auto& v = instance_->embeds_;
    for (auto it = v.begin(); it != v.end(); ++it) {
        if (it->handle == e) {
            CuInsert insHandle = it->insert;
            v.erase(it);
            if (reopenCubaseWindow && insHandle) {
                if (InsertState* ins = instance_->liveInsert(insHandle))
                    ins->editorShown = true;
            }
            return;
        }
    }
}

void PreviewHost::apiEmbedSetBounds(CuEmbed e, CuRect viewport, float, float)
{
    if (!instance_ || !e) return;
    for (auto& em : instance_->embeds_) {
        if (em.handle == e) { em.vp = viewport; return; }
    }
}

void PreviewHost::apiEmbedSetVisible(CuEmbed e, int visible)
{
    if (!instance_ || !e) return;
    for (auto& em : instance_->embeds_) {
        if (em.handle == e) { em.visible = (visible != 0); return; }
    }
}

int PreviewHost::apiEmbedGetInfo(CuEmbed e, CuEmbedInfo* out)
{
    if (!instance_ || !e || !out) return -1;
    for (const auto& em : instance_->embeds_) {
        if (em.handle == e) {
            out->insert = em.insert;
            out->canvas = em.canvas;
            out->width = em.w;
            out->height = em.h;
            out->canResize = em.canResize ? 1 : 0;
            out->cubaseWindowWasOpen = 0;
            out->visible = (em.visible && em.vp.w > 0.f && em.vp.h > 0.f) ? 1 : 0;
            return 0;
        }
    }
    return -1;
}

int PreviewHost::apiEmbedCheckSize(CuEmbed e, float* w, float* h)
{
    if (!instance_ || !e || !w || !h) return -1;
    for (const auto& em : instance_->embeds_) {
        if (em.handle == e) {
            if (!em.canResize) { *w = em.w; *h = em.h; }
            return 0;
        }
    }
    return -1;
}

int PreviewHost::apiEmbedResize(CuEmbed e, float w, float h, float* actualW, float* actualH)
{
    if (!instance_ || !e) return -1;
    for (auto& em : instance_->embeds_) {
        if (em.handle == e) {
            if (!em.canResize) return -1;
            em.w = std::max(40.f, w);
            em.h = std::max(40.f, h);
            if (actualW) *actualW = em.w;
            if (actualH) *actualH = em.h;
            return 0;
        }
    }
    return -1;
}

void PreviewHost::apiCanvasSetVisibilityCallback(CuCanvas c, CuCanvasVisibilityFn fn, void* user)
{
    if (c) C(c)->setVisibilityCallback(fn, user);
}

static void writeMockTopbarState(CuInsertTopbarState* out, const CuInsertTopbarState& src)
{
    if (!out) return;
    uint32_t cap = out->structSize;
    size_t n = (cap == 0 || cap > sizeof(CuInsertTopbarState))
        ? sizeof(CuInsertTopbarState)
        : (size_t)cap;
    if (n >= sizeof(uint32_t)) {
        memcpy(out, &src, n);
        out->structSize = (uint32_t)n;
    } else if (n > 0) {
        memset(out, 0, n);
    }
}

int PreviewHost::apiInsertTopbarState(CuInsert i, CuInsertTopbarState* out)
{
    if (!out) return -1;
    CuInsertTopbarState tmp{};
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins) {
        writeMockTopbarState(out, tmp);
        return -1;
    }
    const auto& m = ins->topbar;
    tmp.hasAutomation = m.hasAutomation ? 1 : 0;
    tmp.hasAB = m.hasAB ? 1 : 0;
    tmp.hasSidechain = m.hasSidechain ? 1 : 0;
    tmp.hasMidiInput = m.hasMidiInput ? 1 : 0;
    tmp.multiProgram = m.multiProgram ? 1 : 0;
    tmp.supportsModulation = m.supportsModulation ? 1 : 0;
    tmp.hasQuickControls = m.hasQuickControls ? 1 : 0;
    tmp.readEnabled = m.readEnabled ? 1 : 0;
    tmp.writeEnabled = m.writeEnabled ? 1 : 0;
    tmp.writeActive = m.writeActive ? 1 : 0;
    tmp.abIsB = m.abIsB ? 1 : 0;
    tmp.sidechainActive = m.sidechainActive ? 1 : 0;
    tmp.midiSignal = m.midiSignal ? 1 : 0;
    tmp.hasModulationConnections = m.hasModulationConnections ? 1 : 0;
    tmp.modulationsOpen = m.modulationsOpen ? 1 : 0;
    tmp.quickControlsOpen = m.quickControlsOpen ? 1 : 0;
    tmp.qcFocusActive = m.qcFocusActive ? 1 : 0;
    tmp.qcFocusLock = m.qcFocusLock;
    writeMockTopbarState(out, tmp);
    return 0;
}

void PreviewHost::apiSetInsertReadEnabled(CuInsert i, int on)
{
    if (!instance_ || !instance_->liveInsert(i)) return;
    for (auto& ins : instance_->scene_.track.inserts)
        if (ins.topbar.hasAutomation) ins.topbar.readEnabled = (on != 0);
    instance_->scheduleEvent(CU_EVENT_INSERT_TOPBAR_CHANGED);
}

void PreviewHost::apiSetInsertWriteEnabled(CuInsert i, int on)
{
    if (!instance_ || !instance_->liveInsert(i)) return;
    for (auto& ins : instance_->scene_.track.inserts) {
        if (ins.topbar.hasAutomation) {
            ins.topbar.writeEnabled = (on != 0);
            if (!on) ins.topbar.writeActive = false;
        }
    }
    instance_->scheduleEvent(CU_EVENT_INSERT_TOPBAR_CHANGED);
}

void PreviewHost::apiSetInsertAB(CuInsert i, int isB)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins || !ins->topbar.hasAB) return;
    ins->topbar.abIsB = (isB != 0);
    instance_->scheduleEvent(CU_EVENT_INSERT_TOPBAR_CHANGED);
}

void PreviewHost::apiInsertCopyAB(CuInsert i)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins) return;
    CU_LOGI("preview: insertCopyAB(%s)", ins->name.c_str());
}

void PreviewHost::apiSetInsertSidechainActive(CuInsert i, int on)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins || !ins->topbar.hasSidechain) return;
    ins->topbar.sidechainActive = (on != 0);
    instance_->scheduleEvent(CU_EVENT_INSERT_TOPBAR_CHANGED);
}

int PreviewHost::apiInsertOpenSidechainSetup(CuInsert i, CuCanvas, const CuPoint*)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins || !ins->topbar.hasSidechain) return -1;
    CU_LOGI("preview: insertOpenSidechainSetup(%s)", ins->name.c_str());
    return 0;
}

int PreviewHost::apiInsertPresetName(CuInsert i, char* buf, int cap)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins) { if (buf && cap > 0) buf[0] = 0; return 0; }
    return copyStr(ins->topbar.preset, buf, cap);
}

int PreviewHost::apiInsertStepPreset(CuInsert i, int delta)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins || !delta) return -1;
    if (!ins->topbar.presets.empty()) {
        int n = (int)ins->topbar.presets.size();
        ins->topbar.presetIndex = ((ins->topbar.presetIndex + delta) % n + n) % n;
        ins->topbar.preset = ins->topbar.presets[ins->topbar.presetIndex];
        instance_->scheduleEvent(CU_EVENT_INSERT_TOPBAR_CHANGED);
    }
    return 0;
}

int PreviewHost::apiInsertOpenPresetBrowser(CuInsert i, CuCanvas, const CuPoint*)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins) return -1;
    CU_LOGI("preview: insertOpenPresetBrowser(%s)", ins->name.c_str());
    return 0;
}

int PreviewHost::apiInsertOpenPresetMenu(CuInsert i, CuCanvas, const CuPoint*)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins) return -1;
    CU_LOGI("preview: insertOpenPresetMenu(%s)", ins->name.c_str());
    return 0;
}

int PreviewHost::apiInsertOpenFunctionsMenu(CuInsert i, CuCanvas, const CuPoint*)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins) return -1;
    CU_LOGI("preview: insertOpenFunctionsMenu(%s)", ins->name.c_str());
    return 0;
}

int PreviewHost::apiInsertToggleModulations(const CuHost*, CuInsert i, CuCanvas, const CuPoint*)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins || !ins->topbar.supportsModulation) return -1;
    bool next = !ins->topbar.modulationsOpen;
    for (auto& other : instance_->scene_.track.inserts) {
        other.topbar.modulationsOpen = false;
        other.topbar.quickControlsOpen = false;
    }
    ins->topbar.modulationsOpen = next;
    instance_->scheduleEvent(CU_EVENT_INSERT_TOPBAR_CHANGED);
    return next ? 1 : 0;
}

int PreviewHost::apiInsertToggleQuickControls(const CuHost*, CuInsert i, CuCanvas, const CuPoint*)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins || !ins->topbar.hasQuickControls) return -1;
    bool next = !ins->topbar.quickControlsOpen;
    for (auto& other : instance_->scene_.track.inserts) {
        other.topbar.modulationsOpen = false;
        other.topbar.quickControlsOpen = false;
    }
    ins->topbar.quickControlsOpen = next;
    instance_->scheduleEvent(CU_EVENT_INSERT_TOPBAR_CHANGED);
    return next ? 1 : 0;
}

int PreviewHost::apiSetInsertQcFocusLock(CuInsert i, int locked)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins || !ins->topbar.hasQuickControls) return -1;
    for (auto& other : instance_->scene_.track.inserts) {
        if (!other.topbar.hasQuickControls) continue;
        if (!locked) {
            other.topbar.qcFocusLock = CU_QC_FOCUS_UNLOCKED;
            other.topbar.qcFocusActive = 0;
            other.topbar.qcLockedName.clear();
        } else if (&other == ins) {
            other.topbar.qcFocusLock = CU_QC_FOCUS_LOCKED_HERE;
            other.topbar.qcFocusActive = 1;
            other.topbar.qcLockedName = ins->name;
        } else {
            other.topbar.qcFocusLock = CU_QC_FOCUS_LOCKED_OTHER;
            other.topbar.qcFocusActive = 0;
            other.topbar.qcLockedName = ins->name;
        }
    }
    instance_->scheduleEvent(CU_EVENT_INSERT_TOPBAR_CHANGED);
    return 0;
}

int PreviewHost::apiInsertOpenQcFocusLockMenu(CuInsert i, CuCanvas, const CuPoint*)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins || !ins->topbar.hasQuickControls) return -1;
    CU_LOGI("preview: insertOpenQcFocusLockMenu(%s)", ins->name.c_str());
    return 0;
}

int PreviewHost::apiInsertQcFocusLockedName(CuInsert i, char* buf, int cap)
{
    InsertState* ins = instance_ ? instance_->liveInsert(i) : nullptr;
    if (!ins) { if (buf && cap > 0) buf[0] = 0; return 0; }
    if (ins->topbar.qcFocusLock == CU_QC_FOCUS_LOCKED_HERE && ins->topbar.qcLockedName.empty())
        return copyStr(ins->name, buf, cap);
    return copyStr(ins->topbar.qcLockedName, buf, cap);
}

void PreviewHost::apiCanvasSetTooltip(CuCanvas c, const char* utf8, const CuRect* anchorDip)
{
    if (c) C(c)->setTooltip(utf8, anchorDip);
}

int PreviewHost::apiCubaseTranslate(const char* englishKey, char* buf, int cap)
{
    std::string s = englishKey ? englishKey : "";
    return copyStr(s, buf, cap);
}

} // namespace preview
