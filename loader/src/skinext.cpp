// Core skin-extension engine: owns the single UIDescription::findTemplate hook, composes core + mod
// template extensions in mod load order, dispatches mod-registered named views through callMod, and
// forwards valueSetText / colorSetPageRefresh. UI thread only.
#include <windows.h>
#include <algorithm>
#include <array>
#include <climits>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "controller.h"
#include "cubase.h"
#include "hooks.h"
#include "log.h"
#include "mods.h"
#include "product.h"
#include "runtime.h"
#include "settings.h"
#include "skinext.h"
#include "skinext_logic.h"
#include "style.h"
#include "symbols.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
}

namespace cucu::skinext {

namespace {

constexpr const char* kEmptyViewTemplate = "cubays.EmptyView";
constexpr const char* kEmptyViewXml =
    "<skin>\n"
    "<template name=\"cubays.EmptyView\">\n"
    "<view size=\"0,0,0,0\" resizable=\"none\"/>\n"
    "</template>\n"
    "</skin>\n";

struct TemplateState {
    std::string                 baseXml;
    std::vector<logic::ExtSpec> exts;
    std::string                 activeCopy;   // empty -> serve Cubase's stock template
};

using FindTemplateFn = void* (__fastcall*)(void* desc, const char* name);
using CreateViewFromNodeFn = void* (__fastcall*)(void* wizard, void* viewNode, void* ictrl, void* binding);
FindTemplateFn       g_origFind = nullptr;
CreateViewFromNodeFn g_origCreateViewFromNode = nullptr;
bool                 g_ready = false;
bool                 g_createViewHooked = false;
bool                 g_inRedirect = false;
logic::DeclinedNodeStack g_declinedNodes;

bool g_indexBuilt = false;
std::map<std::string, std::string, std::less<>> g_templateEntry;  // templateName -> srf entry path
std::map<std::string, std::string, std::less<>> g_baseCache;      // templateName -> raw <template>...</template>
std::map<std::string, uint64_t, std::less<>>    g_templateGen;    // monotonic per-template copy counter (survives unload/reload)
std::map<std::string, TemplateState, std::less<>> g_templates;
int g_nextExtHandle = 1;

// ---------------------------------------------------------------- findTemplate hook
// Plain frame (no C++ objects) so __finally resets g_inRedirect on both C++ exceptions and SEH faults.
void* callRedirectedFind(void* desc, const char* copyName)
{
    void* t = nullptr;
    g_inRedirect = true;
    __try {
        t = g_origFind(desc, copyName);
    } __finally {
        g_inRedirect = false;
    }
    return t;
}

void* __fastcall hkFindTemplate(void* desc, const char* name)
{
    if (g_ready && !g_inRedirect && name && !g_templates.empty()) {
        auto it = g_templates.find(std::string_view(name));
        if (it != g_templates.end() && !it->second.activeCopy.empty()) {
            if (void* t = callRedirectedFind(desc, it->second.activeCopy.c_str()))
                return t;
        }
    }
    return g_origFind(desc, name);
}

// ---------------------------------------------------------------- createViewFromNode hook
// Plain frame (no C++ objects with dtors) so __finally always pops the frame on C++ exceptions and SEH faults.
void* callCreateViewFromNode(void* wizard, void* viewNode, void* ictrl, void* binding, bool* declinedOut)
{
    logic::DeclinedNodeFrame frame;
    void* v = nullptr;
    g_declinedNodes.push(frame, viewNode);
    __try {
        v = g_origCreateViewFromNode(wizard, viewNode, ictrl, binding);
    } __finally {
        *declinedOut = g_declinedNodes.pop(frame);
    }
    return v;
}

void releaseDeclinedView(void* v)
{
    if (!v) return;
    __try {
        using ReleaseFn = uint32_t (__fastcall*)(void*);
        (*reinterpret_cast<ReleaseFn**>(v))[2](v);   // FObject::release (vslot 2, +0x10)
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// Sole caller is UIWizard::createViewItem (0x3587C80), which jumps straight to returning NULL when this
// returns NULL — before FLayoutNodeGateway (0x3800C50) stamps the <view>'s size= and before parent->addView()
// inserts a child (and its flow-layout gap) into the container.
void* __fastcall hkCreateViewFromNode(void* wizard, void* viewNode, void* ictrl, void* binding)
{
    if (!g_ready || !viewNode || !onUiThread())
        return g_origCreateViewFromNode(wizard, viewNode, ictrl, binding);
    bool declined = false;
    void* v = callCreateViewFromNode(wizard, viewNode, ictrl, binding, &declined);
    if (declined) {
        if (v) releaseDeclinedView(v);
        return nullptr;
    }
    return v;
}

// ---------------------------------------------------------------- lazy skin.srf index
bool ensureBaseTemplate(const std::string& templateName, std::string& out)
{
    if (auto it = g_baseCache.find(templateName); it != g_baseCache.end()) {
        out = it->second;
        return true;
    }
    if (!g_indexBuilt) {
        g_indexBuilt = true;
        std::string foundBase;
        size_t files = 0;
        bool ok = style::srfForEachXml(style::skinPath(), [&](const std::string& entry, const std::string& content) {
            ++files;
            for (const std::string& tn : logic::scanTemplateNames(content)) {
                g_templateEntry.emplace(tn, entry);
                if (foundBase.empty() && tn == templateName)
                    foundBase = logic::extractTemplate(content, templateName);
            }
        });
        if (!ok) {
            CU_LOGE("skinext: could not index templates from skin.srf");
            return false;
        }
        CU_LOGI("skinext: indexed %zu templates across %zu skin XML files", g_templateEntry.size(), files);
        if (!foundBase.empty()) {
            g_baseCache.emplace(templateName, foundBase);
            out = std::move(foundBase);
            return true;
        }
    }
    auto eit = g_templateEntry.find(templateName);
    if (eit == g_templateEntry.end()) return false;
    std::string xml;
    if (!style::srfReadOnce(style::skinPath(), eit->second.c_str(), xml)) {
        CU_LOGE("skinext: could not read '%s' from skin.srf for template '%s'",
                eit->second.c_str(), templateName.c_str());
        return false;
    }
    std::string base = logic::extractTemplate(xml, templateName);
    if (base.empty()) return false;
    g_baseCache.emplace(templateName, base);
    out = std::move(base);
    return true;
}

int ownerOrderOf(const std::string& owner)
{
    if (owner == product::kId) return -1;
    const auto& list = mods();
    for (size_t i = 0; i < list.size(); ++i)
        if (list[i].id == owner) return (int)i;
    return INT_MAX;
}

void ensureEmptyViewTemplate()
{
    if (!cb::skinHasTemplate(kEmptyViewTemplate) && !cb::skinAddXml(kEmptyViewXml))
        CU_LOGW("skinext: could not merge %s template", kEmptyViewTemplate);
}

// Rebuilds `st` and merges a fresh copy into Cubase's live skin.
// When `newestHandle > 0`: if that extension is skipped or merge fails, drops it, preserves or rebuilds the
// remaining extensions, sets `*newestErr` to the failure code, and returns false.
// When `newestHandle == 0` (removal / reinject): drops the newest extension on merge failure and rebuilds until
// merge succeeds or no extensions remain.
bool rebuildTemplate(const std::string& tmplName, TemplateState& st, int newestHandle, int* newestErr)
{
    if (newestErr) *newestErr = logic::kOk;
    if (st.exts.empty()) {
        st.activeCopy.clear();
        return true;
    }

    auto eraseHandle = [&](int h) {
        st.exts.erase(std::remove_if(st.exts.begin(), st.exts.end(),
                                     [h](const logic::ExtSpec& e) { return e.handle == h; }),
                      st.exts.end());
    };

    bool newestDropped = false;
    while (!st.exts.empty()) {
        uint64_t gen = ++g_templateGen[tmplName];
        std::string copyName = logic::copyTemplateName(tmplName, gen);
        logic::ComposeResult res = logic::compose(st.baseXml, tmplName, copyName, st.exts);

        // If the newly added extension itself failed to apply (missing anchor / malformed XML), drop it and
        // leave the previous active build untouched.
        if (newestHandle > 0 && !newestDropped) {
            for (const auto& s : res.skipped) {
                if (s.handle == newestHandle) {
                    CU_LOGW("skinext: template '%s' extension #%d failed (%d) - skipped", tmplName.c_str(), newestHandle, s.code);
                    eraseHandle(newestHandle);
                    if (newestErr) *newestErr = s.code;
                    return false;
                }
            }
        }

        for (const auto& s : res.skipped)
            CU_LOGW("skinext: template '%s' extension #%d skipped (%d)", tmplName.c_str(), s.handle, s.code);

        if (!res.ok) {
            st.activeCopy.clear();
            if (newestHandle > 0 && !newestDropped && newestErr) *newestErr = logic::kMergeFailed;
            return false;
        }

        bool merged = false;
        bool coreOk = callCore("skinext merge", [&] { merged = cb::skinAddXml(res.xml.c_str()); });
        if (coreOk && merged) {
            st.activeCopy = std::move(copyName);
            CU_LOGI("skinext: '%s' -> '%s' (%zu ext(s))", tmplName.c_str(), st.activeCopy.c_str(), res.applied.size());
            return !newestDropped;
        }

        CU_LOGE("skinext: '%s' merge failed for '%s' - dropping newest extension and rebuilding",
                tmplName.c_str(), copyName.c_str());
        int dropHandle = 0;
        if (newestHandle > 0 && !newestDropped) {
            dropHandle = newestHandle;
            newestDropped = true;
            if (newestErr) *newestErr = logic::kMergeFailed;
        } else {
            // Prefer dropping the newest mod extension before ever dropping a core extension.
            int bestMod = -1, bestAny = -1;
            for (const auto& e : st.exts) {
                if (e.owner != product::kId && e.handle > bestMod) bestMod = e.handle;
                if (e.handle > bestAny) bestAny = e.handle;
            }
            dropHandle = bestMod > 0 ? bestMod : bestAny;
        }
        if (dropHandle <= 0) {
            st.activeCopy.clear();
            return false;
        }
        eraseHandle(dropHandle);
    }

    st.activeCopy.clear();
    return false;
}

int addExtension(const std::string& owner, const char* templateName, const char* anchor, int32_t where, const char* xml)
{
    if (!onUiThread()) return logic::kBadArg;
    if (!g_ready) return logic::kUnavailable;
    if (!logic::validTemplateName(templateName) || !logic::validAnchor(anchor) ||
        where < CU_SKIN_BEFORE || where > CU_SKIN_WRAP_ROW || !logic::validXmlFragment(xml))
        return logic::kBadArg;

    std::string tmplName(templateName);
    auto it = g_templates.find(tmplName);
    if (it == g_templates.end()) {
        std::string baseXml;
        if (!ensureBaseTemplate(tmplName, baseXml)) {
            CU_LOGW("skinext: [%s] template '%s' not found in skin.srf", owner.c_str(), tmplName.c_str());
            return logic::kNoTemplate;
        }
        TemplateState st;
        st.baseXml = std::move(baseXml);
        it = g_templates.emplace(tmplName, std::move(st)).first;
    }

    logic::ExtSpec spec;
    spec.handle = g_nextExtHandle++;
    spec.ownerOrder = ownerOrderOf(owner);
    spec.owner = owner;
    spec.anchor = anchor;
    spec.where = where;
    spec.xml = xml;

    const int handle = spec.handle;
    it->second.exts.push_back(std::move(spec));
    int err = logic::kOk;
    bool ok = rebuildTemplate(tmplName, it->second, handle, &err);
    if (!ok) {
        if (it->second.exts.empty()) g_templates.erase(it);
        return err < 0 ? err : logic::kMergeFailed;
    }
    return handle;
}

void removeExtension(const std::string& owner, int handle)
{
    if (!onUiThread() || handle <= 0) return;
    for (auto it = g_templates.begin(); it != g_templates.end(); ++it) {
        auto& exts = it->second.exts;
        auto found = std::find_if(exts.begin(), exts.end(), [&](const logic::ExtSpec& e) {
            return e.handle == handle && e.owner == owner;
        });
        if (found == exts.end()) continue;
        std::string tmplName = it->first;
        exts.erase(found);
        if (exts.empty()) {
            it->second.activeCopy.clear();
            g_templates.erase(it);
            CU_LOGI("skinext: [%s] removed last extension #%d on '%s' (restored stock)",
                    owner.c_str(), handle, tmplName.c_str());
        } else {
            rebuildTemplate(tmplName, it->second, 0, nullptr);
        }
        return;
    }
}

// ---------------------------------------------------------------- named views
logic::ViewSlotTable g_viewSlots;

void* makeEmptyView()
{
    void* v = nullptr;
    callCore("skinext empty view", [&] {
        ensureEmptyViewTemplate();
        v = cb::skinCreateView(kEmptyViewTemplate, nullptr);
    });
    return v;
}

void* declineView(void* viewNode)
{
    if (g_createViewHooked && g_declinedNodes.markDeclined(viewNode))
        return nullptr;   // hkCreateViewFromNode releases Cubase's fallback UView and returns nullptr
    return makeEmptyView();
}

void* dispatchView(int slot, void* viewNode, void* ictrl)
{
    if (!g_ready) return nullptr;
    std::string owner, name;
    CuSkinViewFactory fn = nullptr;
    void* user = nullptr;
    if (!g_viewSlots.copyActive(slot, owner, name, fn, user)) return declineView(viewNode);

    CuSkinViewSite site{};
    site.structSize = sizeof(CuSkinViewSite);
    site.name = name.c_str();
    site.controller = ictrl;

    CuView result = nullptr;
    bool ok = callMod(owner, "skinView factory", [&] { result = fn(user, &site); });
    if (!ok || !result) return declineView(viewNode);
    return result;
}

using NativeViewFactory = void* (*)(void*, void*);

template <int Slot>
void* viewThunk(void* viewNode, void* ictrl)
{
    return dispatchView(Slot, viewNode, ictrl);
}

template <size_t... Is>
constexpr std::array<NativeViewFactory, sizeof...(Is)> makeThunkTable(std::index_sequence<Is...>)
{
    return { &viewThunk<(int)Is>... };
}

constexpr auto kViewThunks = makeThunkTable(std::make_index_sequence<logic::kMaxViewSlots>{});

} // namespace

// ---------------------------------------------------------------- core lifecycle
void start()
{
    uintptr_t find = sym::get("UIDescription::findTemplate");
    if (!find) {
        CU_LOGW("skinext: UIDescription::findTemplate unresolved - skin extension disabled");
        return;
    }
    if (!hooks::install(find, (void*)&hkFindTemplate, (void**)&g_origFind, "UIDescription::findTemplate")) {
        CU_LOGE("skinext: could not hook UIDescription::findTemplate - skin extension disabled");
        return;
    }
    if (uintptr_t createFromNode = sym::get("UIWizard::createViewFromNode")) {
        if (hooks::install(createFromNode, (void*)&hkCreateViewFromNode, (void**)&g_origCreateViewFromNode,
                           "UIWizard::createViewFromNode")) {
            g_createViewHooked = true;
        } else {
            CU_LOGW("skinext: could not hook UIWizard::createViewFromNode - declined named views will fall back to EmptyView");
        }
    } else {
        CU_LOGW("skinext: UIWizard::createViewFromNode unresolved - declined named views will fall back to EmptyView");
    }
    g_ready = true;
    callCore("skinext init empty view", [] { ensureEmptyViewTemplate(); });
    CU_LOGI("skinext: ready");
}

void stop()
{
    g_ready = false;
    g_createViewHooked = false;
    g_declinedNodes.clear();
    g_viewSlots.deactivateAll();
    g_templates.clear();
}

void reinject()
{
    if (!g_ready) return;
    ensureEmptyViewTemplate();
    for (auto it = g_templates.begin(); it != g_templates.end();) {
        if (it->second.exts.empty()) {
            it = g_templates.erase(it);
            continue;
        }
        // On a skin swap Cubase installs a fresh UIDescription without any previously merged copies.
        it->second.activeCopy.clear();
        rebuildTemplate(it->first, it->second, 0, nullptr);
        if (it->second.exts.empty()) it = g_templates.erase(it);
        else ++it;
    }
}

void ownerUnloading(const std::string& owner)
{
    if (owner.empty()) return;
    // Drop named views first so no factory callback can run for this owner during or after teardown.
    g_viewSlots.deactivateOwner(owner);
    // Remove all template extensions owned by `owner` and rebuild any affected templates.
    for (auto it = g_templates.begin(); it != g_templates.end();) {
        auto& exts = it->second.exts;
        size_t before = exts.size();
        exts.erase(std::remove_if(exts.begin(), exts.end(),
                                  [&](const logic::ExtSpec& e) { return e.owner == owner; }),
                   exts.end());
        if (exts.size() == before) { ++it; continue; }
        if (exts.empty()) {
            CU_LOGI("skinext: [%s] unloading - restored stock '%s'", owner.c_str(), it->first.c_str());
            it = g_templates.erase(it);
        } else {
            rebuildTemplate(it->first, it->second, 0, nullptr);
            if (it->second.exts.empty()) it = g_templates.erase(it);
            else ++it;
        }
    }
}

bool available() { return g_ready; }

bool colorSetPageRefreshAvailable() { return settings::colorSetPageRefreshAvailable(); }

// ---------------------------------------------------------------- core-internal helpers
int extendCore(const char* templateName, const char* anchor, int32_t where, const char* xml)
{
    return addExtension(product::kId, templateName, anchor, where, xml);
}

void removeCore(int handle)
{
    removeExtension(product::kId, handle);
}

bool isCoreActive(int handle)
{
    if (!g_ready || handle <= 0) return false;
    for (const auto& kv : g_templates) {
        if (kv.second.activeCopy.empty()) continue;
        for (const auto& e : kv.second.exts) {
            if (e.handle == handle && e.owner == product::kId) return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------- CuHost generation-4 API
int extend(const CuHost* self, const CuSkinExtension* ext)
{
    std::string owner;
    if (!onUiThread() || !liveHostId(self, owner) || !ext) return logic::kBadArg;
    if (ext->structSize != 0 && ext->structSize < sizeof(CuSkinExtension)) return logic::kBadArg;
    return addExtension(owner, ext->templateName, ext->anchor, ext->where, ext->xml);
}

void remove(const CuHost* self, int handle)
{
    std::string owner;
    if (!onUiThread() || !liveHostId(self, owner)) return;
    removeExtension(owner, handle);
}

int viewRegister(const CuHost* self, const char* name, CuSkinViewFactory fn, void* user)
{
    std::string owner;
    if (!onUiThread() || !liveHostId(self, owner)) return logic::kBadArg;
    if (!g_ready || !sym::get("UIWizard::registerNamedView")) return logic::kUnavailable;
    if (!fn || !logic::validViewName(owner, name)) return logic::kBadArg;

    bool coreOk = true;
    bool regOk = true;
    int slot = -1;
    logic::ViewRegOutcome outcome = logic::ViewRegOutcome::BadArg;
    int rc = g_viewSlots.registerView(
        owner, name, fn, user,
        [&](int s) {
            regOk = false;
            coreOk = callCore("skinext registerNamedView", [&] {
                regOk = cb::registerNamedView(name, kViewThunks[s]);
            });
            return coreOk && regOk;
        },
        &slot, &outcome);

    if (rc > 0) {
        CU_LOGI("skinext: [%s] registered view '%s' (handle %d)", owner.c_str(), name, rc);
        return rc;
    }
    switch (outcome) {
    case logic::ViewRegOutcome::AlreadyActive:
        CU_LOGW("skinext: [%s] view '%s' is already registered", owner.c_str(), name);
        break;
    case logic::ViewRegOutcome::PreviouslyRetired:
        CU_LOGW("skinext: [%s] view '%s' previously collided in Cubase and its slot %d is retired",
                owner.c_str(), name, slot);
        break;
    case logic::ViewRegOutcome::SlotLimit:
        CU_LOGE("skinext: [%s] named view slot limit (%d) reached for '%s'",
                owner.c_str(), logic::kMaxViewSlots, name);
        break;
    case logic::ViewRegOutcome::RetiredOnBindFail:
        if (!coreOk)
            CU_LOGE("skinext: [%s] UIWizard::registerNamedView faulted for '%s' - retiring thunk slot %d",
                    owner.c_str(), name, slot);
        else
            CU_LOGE("skinext: [%s] UIWizard::registerNamedView reported a name clash for '%s' - retiring thunk slot %d",
                    owner.c_str(), name, slot);
        break;
    default:
        break;
    }
    return rc;
}

void viewUnregister(const CuHost* self, int handle)
{
    std::string owner;
    if (!onUiThread() || !liveHostId(self, owner) || handle <= 0) return;
    std::string name;
    if (g_viewSlots.unregisterView(owner, handle, &name))
        CU_LOGI("skinext: [%s] unregistered view '%s' (handle %d)", owner.c_str(), name.c_str(), handle);
}

void valueSetText(CuController c, int tag, const char* utf8)
{
    if (!onUiThread() || !c) return;
    callCore("skinext valueSetText", [&] { ctrl::setString(c, tag, utf8 ? utf8 : ""); });
}

void colorSetPageRefresh(const CuHost* self)
{
    std::string owner;
    if (!onUiThread() || !liveHostId(self, owner)) return;
    settings::refreshColorSetPage();
}

} // namespace cucu::skinext
