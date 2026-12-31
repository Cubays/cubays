#pragma once
#include <windows.h>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>
#include <cubays/cubays.h>
#include <cubays/service_popup.h>
#include "scene.h"

namespace cucu { class Canvas; }

namespace preview {

void setUiLanguageCode(int lang);
void setModExitWake(void (*fn)());

class PreviewHost {
public:
    PreviewHost();
    ~PreviewHost();

    void setScene(const Scene& s);
    void stageScene(const Scene& s);
    Scene& scene() { return scene_; }
    const Scene& scene() const { return scene_; }

    void setPostTarget(HWND hwnd, UINT msg);
    void drainPostQueue();

    void setOwnerHwnd(HWND hwnd) { ownerHwnd_ = hwnd; }
    void setViewportSize(float w, float h) { viewportW_ = w; viewportH_ = h; }
    CuView mockView() const;
    const CuHost* initStandalone(HWND ownerHwnd, const std::string& modId = "standalone",
                                 const std::string& lang = "en", float viewW = 1280.f, float viewH = 800.f);
    const CuHost* host() const;

    // Virtualize mouse capture & focus in scripted shot mode so OS focus does not
    // interrupt drags on the hidden canvas window.
    void setVirtualInput(bool on) { virtualInput_ = on; }

    bool loadMod(const std::wstring& modDir, const std::wstring& shadowDir, std::string& err,
                 bool* sharingViolation = nullptr);
    void beginExit();
    void freeModule();

    void closeAllPopups();
    std::vector<CuCanvas> openPopups(bool shownOnly = false) const;
    bool sendPopupMouse(CuCanvas c, CuMouseKind kind, CuPoint posDip, int button = 0,
                        int modifiers = 0, float wheelY = 0.f, float wheelX = 0.f);
    bool renderPopupPng(CuCanvas c, const std::wstring& outPath,
                        unsigned int* outW = nullptr, unsigned int* outH = nullptr);
    bool renderPopupsComposited(const std::wstring& outPath, int pad = 0,
                                unsigned int* outW = nullptr, unsigned int* outH = nullptr);

    void notifyEvent(CuEvent ev);
    void scheduleEvent(CuEvent ev);

    const std::string& modId() const { return modId_; }
    const std::wstring& dllPath() const { return dllPath_; }
    const std::wstring& manifestPath() const { return manifestPath_; }
    bool hasTab() const { return hasTab_; }
    const CuCanvasClass& tabCanvas() const { return tabCanvas_; }
    const std::wstring& tabTitle() const { return tabTitle_; }

private:
    struct HostTable;
    struct Subscription { int token; CuEventFn fn; void* user; };
    struct PostTask { uint64_t gen; void (*fn)(void*); void* ctx; };
    struct MockEmbed {
        CuEmbed handle = nullptr;
        CuCanvas canvas = nullptr;
        CuInsert insert = nullptr;
        float w = 620.f;
        float h = 260.f;
        bool canResize = false;
        bool visible = false;
        CuRect vp{};
        CuEmbedEventFn onEvent = nullptr;
        void* user = nullptr;
    };
    struct PopupEntry {
        cucu::Canvas* canvas = nullptr;
        std::string modId;
        uint32_t flags = 0;
        CuRect rect{};
        RECT screenRect{};
        bool shown = false;
        std::vector<uint32_t> keys;
    };

    static PreviewHost* instance_;

    Scene scene_;
    Scene pendingScene_;
    bool hasPendingScene_ = false;
    CuTrack trackHandle_ = nullptr;
    std::vector<CuInsert> insertHandles_;
    CuTrack pendingTrackHandle_ = nullptr;
    std::vector<CuInsert> pendingInsertHandles_;
    uintptr_t nextTrackId_ = 1;
    uintptr_t nextInsertId_ = 1;

    std::string modId_;
    std::wstring modDir_;
    std::wstring dllPath_;
    std::wstring manifestPath_;
    std::wstring shadowPath_;
    HMODULE module_ = nullptr;
    CuModExitFn exitFn_ = nullptr;
    HostTable* table_ = nullptr;
    uint64_t generation_ = 0;

    bool hasTab_ = false;
    std::string tabId_;
    std::wstring tabTitle_;
    CuCanvasClass tabCanvas_{};

    std::vector<Subscription> subs_;
    int nextSubToken_ = 1;
    std::vector<MockEmbed> embeds_;
    std::set<CuInsert> ending_;   // inserts whose INSERT_GONE callback is running: live calls on them do nothing
    uintptr_t nextEmbedId_ = 1;

    bool virtualInput_ = false;
    bool virtualCaptured_ = false;
    bool virtualFocused_ = false;

    HWND postTarget_ = nullptr;
    UINT postMsg_ = 0;
    HWND ownerHwnd_ = nullptr;
    float viewportW_ = 1280.f;
    float viewportH_ = 800.f;
    std::vector<PopupEntry> popups_;
    CRITICAL_SECTION postCs_{};
    std::vector<PostTask> postQueue_;
    std::vector<CuEvent> pendingEvents_;
    std::map<CuInsert, bool> pendingActive_;
    std::map<CuInsert, bool> pendingBypassed_;

    void populateHostTable(HostTable* t);
    bool computePopupScreenRect(const CuRect& rect, RECT& outScreen) const;
    void onPopupClosed(cucu::Canvas* c);
    void assignHandles(const Scene& next, bool keep, CuTrack& track, std::vector<CuInsert>& inserts);
    void commitStagedScene();
    bool commitPendingInserts();
    TrackState* findTrack(CuTrack t);
    InsertState* findInsert(CuInsert i);
    TrackState* liveTrack(CuTrack t);
    InsertState* liveInsert(CuInsert i);

    // CuHost static callbacks
    static void apiLog(const CuHost* self, CuLogLevel lvl, const char* fmt, ...);
    static void apiPostToUi(const CuHost* self, void (*fn)(void*), void* ctx);
    static int  apiSettingGet(const CuHost* self, const char* key, char* buf, int cap);
    static void apiSettingSet(const CuHost* self, const char* key, const char* value);
    static int  apiZoneTabRegister(const CuHost* self, const CuZoneTabDesc* desc);
    static void apiZoneTabUnregister(const char* id);
    static int  apiZoneTabRegisterIn(const CuHost* self, uint32_t zones, const CuZoneTabDesc* desc);
    static void apiZoneTabUnregisterIn(const char* id, uint32_t zones);
    static int  apiCanvasZone(CuCanvas c);
    static int  apiProjectDir(char* buf, int cap);
    static CuChildView   apiChildViewCreate(const CuHost* self, CuCanvas c, const CuChildViewDesc* desc);
    static CuFloatWindow apiFloatWindowCreate(const CuHost* self, CuCanvas ownerCanvas, const CuFloatWindowDesc* desc);

    static void*    apiCanvasUser(CuCanvas c);
    static void     apiCanvasSetData(CuCanvas c, void* d);
    static void*    apiCanvasData(CuCanvas c);
    static CuRect   apiCanvasBounds(CuCanvas c);
    static void     apiCanvasInvalidate(CuCanvas c);
    static void     apiCanvasCapture(CuCanvas c, int on);
    static void     apiCanvasFocus(CuCanvas c);
    static void     apiCanvasCursor(CuCanvas c, int k);
    static CuColor  apiStyleColor(CuColorRole r);
    static CuColor  apiSkinColor(const char* n, CuColor f);
    static uint32_t apiIconGlyph(const char* n);

    static void  apiDrawFillRect(CuCanvas c, CuRect r, CuColor col, float rad);
    static void  apiDrawStrokeRect(CuCanvas c, CuRect r, CuColor col, float rad, float w);
    static void  apiDrawLine(CuCanvas c, CuPoint a, CuPoint b, CuColor col, float w);
    static void  apiDrawArc(CuCanvas c, CuPoint ctr, float r, float s, float sw, CuColor col, float w);
    static void  apiDrawCircle(CuCanvas c, CuPoint ctr, float r, CuColor col, int f, float w);
    static void  apiDrawText(CuCanvas c, CuRect r, const char* s, CuFontRole f, CuColor col, CuAlign a);
    static void  apiDrawTextRotated(CuCanvas c, CuRect r, const char* s, CuFontRole f, CuColor col);
    static void  apiDrawIcon(CuCanvas c, CuRect r, uint32_t g, CuColor col, float sz);
    static float apiMeasureText(CuCanvas c, const char* s, CuFontRole f);
    static void  apiPushClip(CuCanvas c, CuRect r);
    static void  apiPopClip(CuCanvas c);

    static CuTrack  apiActiveTrack(void);
    static int      apiTrackName(CuTrack t, char* buf, int cap);
    static int      apiInsertCount(CuTrack t);
    static CuInsert apiInsertAt(CuTrack t, int slot);
    static int      apiInsertSlotIndex(CuInsert i);
    static int      apiInsertName(CuInsert i, char* buf, int cap);
    static int      apiInsertBypassed(CuInsert i);
    static void     apiSetInsertBypassed(CuInsert i, int on);
    static int      apiInsertActive(CuInsert i);
    static void     apiSetInsertActive(CuInsert i, int on);
    static void     apiOpenInsertEditor(CuInsert i);
    static void*    apiInsertEditController(CuInsert i);
    static int      apiParamCount(CuInsert i);
    static int      apiParamInfo(CuInsert i, int index, CuParamInfo* out);
    static double   apiParamGet(CuInsert i, uint32_t id);
    static int      apiParamToString(CuInsert i, uint32_t id, double normalized, char* buf, int cap);
    static void     apiParamBeginEdit(CuInsert i, uint32_t id);
    static void     apiParamPerformEdit(CuInsert i, uint32_t id, double normalized);
    static void     apiParamEndEdit(CuInsert i, uint32_t id);
    static int      apiSubscribe(const CuHost* self, CuEventFn fn, void* user);
    static void     apiUnsubscribe(int token);

    static const char* apiUiLanguage(void);
    static const void* apiLoaderApi(const CuHost* self, uint32_t version);
    static int         apiInsertOpenSelector(CuTrack t, int slot);
    static int         apiInsertEditorShown(CuInsert i);
    static void        apiShowInsertEditor(CuInsert i, int show);

    static int     apiCanvasVisible(CuCanvas c);
    static CuEmbed apiEmbedOpen(const CuHost* self, CuCanvas canvas, CuInsert insert,
                                const CuEmbedDesc* desc, CuEmbedInfo* outInfo);
    static void    apiEmbedClose(CuEmbed e, int reopenCubaseWindow);
    static void    apiEmbedSetBounds(CuEmbed e, CuRect viewport, float scrollX, float scrollY);
    static void    apiEmbedSetVisible(CuEmbed e, int visible);
    static int     apiEmbedGetInfo(CuEmbed e, CuEmbedInfo* out);
    static int     apiEmbedCheckSize(CuEmbed e, float* w, float* h);
    static int     apiEmbedResize(CuEmbed e, float w, float h, float* actualW, float* actualH);
    static void    apiCanvasSetVisibilityCallback(CuCanvas c, CuCanvasVisibilityFn fn, void* user);

    static int  apiInsertTopbarState(CuInsert i, CuInsertTopbarState* out);
    static void apiSetInsertReadEnabled(CuInsert i, int on);
    static void apiSetInsertWriteEnabled(CuInsert i, int on);
    static void apiSetInsertAB(CuInsert i, int isB);
    static void apiInsertCopyAB(CuInsert i);
    static void apiSetInsertSidechainActive(CuInsert i, int on);
    static int  apiInsertOpenSidechainSetup(CuInsert i, CuCanvas canvas, const CuPoint* anchor);
    static int  apiInsertPresetName(CuInsert i, char* buf, int cap);
    static int  apiInsertStepPreset(CuInsert i, int delta);
    static int  apiInsertOpenPresetBrowser(CuInsert i, CuCanvas canvas, const CuPoint* anchor);
    static int  apiInsertOpenPresetMenu(CuInsert i, CuCanvas canvas, const CuPoint* anchor);
    static int  apiInsertOpenFunctionsMenu(CuInsert i, CuCanvas canvas, const CuPoint* anchor);
    static int  apiInsertToggleModulations(const CuHost* self, CuInsert i, CuCanvas canvas, const CuPoint* anchor);
    static int  apiInsertToggleQuickControls(const CuHost* self, CuInsert i, CuCanvas canvas, const CuPoint* anchor);
    static int  apiSetInsertQcFocusLock(CuInsert i, int locked);
    static int  apiInsertOpenQcFocusLockMenu(CuInsert i, CuCanvas canvas, const CuPoint* anchor);
    static int  apiInsertQcFocusLockedName(CuInsert i, char* buf, int cap);

    static void apiCanvasSetTooltip(CuCanvas c, const char* utf8, const CuRect* anchorDip);
    static int  apiCubaseTranslate(const char* englishKey, char* buf, int cap);
    static const void* apiService(const CuHost* self, const char* name, uint32_t version);

    static int apiPopupOpen(const CuHost* self, const CuPopupDesc* desc, CuCanvas* out);
    static int apiPopupPlace(const CuHost* self, CuCanvas popup, CuView view, const CuRect* rect);
    static int apiPopupClose(const CuHost* self, CuCanvas popup);
    static int apiPopupSpace(CuView view, CuRect* shown, CuRect* window);
};

} // namespace preview
