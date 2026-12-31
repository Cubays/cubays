#include <windows.h>
#include <psapi.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include "pluginterfaces/base/iupdatehandler.h"
#include "com.h"
#include "cubase.h"
#include "hooks.h"
#include "kept_walk.h"
#include "log.h"
#include "symbols.h"
#include "tracks_logic.h"
#include "watchdog.h"

namespace cucu::cb {

namespace {
const char* const kRequired[] = {
    "UIWizard::instance", "UIWizard::addXml", "UIWizard::defineCondition", "UIWizard::setDescription",
    "UIDescription::findTemplate", "UIWizard::registerNamedView",
    "UValueContainer::ctor", "UValueContainer::addValue",
    "ProviderRegistry::instance",
    "gProject", "Tracks::collectSelected",
    "MSelection::listeners", "ListenerList::add", "ListenerList::remove",
};

int O(const char* n) { return sym::off(n); }

// ---------------------------------------------------------------------------
// Layout self-check. Offsets and vtable slots are plain numbers read from one build; if
// they are wrong, Cubays reads some other field without any error. Two defences:
//  1. sym::trusted(): only the build the map was made from gets to use them.
//  2. verifyLayout(): even then, the vtable slots we call must exist and point into code,
//     and live objects are checked against their class name before a field is read (guard()).
// ---------------------------------------------------------------------------
struct SlotUse { const char* rtti; uint32_t colOff; const char* offs[8]; };
const SlotUse kSlotUses[] = {
    { ".?AVFObject@Steinberg@@",       0,    { "FObject.vslot.isTypeOf", "FObject.vslot.addDependent",
                                               "FObject.vslot.removeDependent", "FObject.vslot.changed",
                                               "FObject.vslot.deferUpdate" } },
    { ".?AVCmObject@Steinberg@@",      0,    { "CmObject.vslot.notify" } },
    { ".?AVFNode@Steinberg@@",         0,    { "FNode.vslot.getName", "FNode.vslot.countChildren", "FNode.vslot.getChild" } },
    { ".?AVAPluginSlot@Steinberg@@",   0,    { "APluginSlot.vslot.getDevice", "APluginSlot.vslot.setDeactivated",
                                               "APluginSlot.vslot.isDeactivated", "APluginSlot.vslot.setBypass",
                                               "APluginSlot.vslot.isBypassed" } },
    { ".?AVPDeviceNode@Steinberg@@",   0,    { "PDeviceNode.vslot.getValueByTag",
                                               "PDeviceNode.vslot.getPresetChoiceValue" } },
    { ".?AVPDeviceNode@Steinberg@@",   0x48, { "IDevice.vslot.getPath" } },
    { ".?AVVstCtrlEffect@Steinberg@@", 0x40, { "IController.vslot.lookupValue", "IController.vslot.checkCondition",
                                               "IController.vslot.getObject" } },
    { ".?AVVstCtrlInternalEffect@Steinberg@@", 0, { "PDeviceNode.vslot.getProgramList",
                                                    "PDeviceNode.vslot.getUnitCount",
                                                    "PDeviceNode.vslot.getUnitNode",
                                                    "Effect.vslot.createQuickControls" } },
    { ".?AVPPlugQuickControls@Steinberg@@", 0,     { "QcNode.vslot.removeAll" } },
    { ".?AVPPlugQuickControls@Steinberg@@", 0x40,  { "IController.vslot.lookupValue" } },
    { ".?AVPPlugQuickControls@Steinberg@@", 0x250, { "IQuickControls.vslot.count", "IQuickControls.vslot.getDestination",
                                                     "IQuickControls.vslot.setDestination" } },
    { ".?AVVstUnitProgramList@Steinberg@@", 0, { "ProgramList.vslot.getProgramCount",
                                                 "ProgramList.vslot.getSubListCount" } },
    { ".?AVValue@Binding@Steinberg@@", 0,    { "BindingValue.vslot.getMin", "BindingValue.vslot.getMax",
                                               "BindingValue.vslot.valueAtIndex" } },
    { ".?AVValue@Binding@Steinberg@@", 0x10, { "IValue.vslot.toString", "IValue.vslot.getInt", "IValue.vslot.setInt",
                                               "IValue.vslot.edit" } },
    { ".?AVUView@Steinberg@@",         0,    { "UView.vslot.getWindow", "UView.vslot.insertView", "UView.vslot.removeView" } },
    { ".?AVUContainer@Steinberg@@",    0,    { "UContainer.vslot.relayout" } },
    { ".?AVUPopupWindow@Steinberg@@",  0,    { "UWindow.vslot.show", "UWindow.vslot.addView" } },
    { ".?AVUMenu@Steinberg@@",         0xD0, { "UMenu.vslot.removeAll", "UMenu.vslot.countItems" } },
    { ".?AVFString@Steinberg@@",       0,    {} },
    { ".?AVUIWizard@Steinberg@@",      0,    { "UIWizard.vslot.createView" } },
    { ".?AVFController@Steinberg@@",   0,    { "FController.vslot.onValueChanged" } },
    { ".?AVUValueContainer@Steinberg@@", 0,  { "UValueContainer.primarySlots" } },   // a count: the vtable must be exactly that long
};

// The project path reads of projectDir only: looked up in the same scan as kSlotUses but judged on their own, so a
// change there turns off projectDir, not the core.
const SlotUse kProjectSlotUses[] = {
    { ".?AVMRoot@Steinberg@@",         0x98, { "IProject.vslot.getPath" } },
    { ".?AVFNPath@Steinberg@@",        0,    { "FNPath.vslot.getName", "FNPath.vslot.getPath" } },
    { ".?AVFNPath@Steinberg@@",        0x10, {} },
};

// The project's display name only (projectName): judged on its own, so a change there turns off the name, not the project
// path reads.
const SlotUse kProjectNameSlotUses[] = {
    { ".?AVMRoot@Steinberg@@",         0,    { "MRoot.vslot.getName" } },
};

// The track Inspector section calls (inspector.cpp): looked up in the same scan as kSlotUses but judged on their own,
// so a change there turns off Inspector sections, not the core. The model / item / filter vtables are kept to check
// the objects before they are called.
const SlotUse kInspectorSlotUses[] = {
    { ".?AVModelImpl@CustomSettings@Steinberg@@", 0, { "CustomSettings.Model.vslot.getRoot",
                                                       "CustomSettings.Model.vslot.focusPath" } },
    { ".?AVItemImpl@CustomSettings@Steinberg@@",  0, { "CustomSettings.Item.vslot.condition",
                                                       "CustomSettings.Item.vslot.setCondition",
                                                       "CustomSettings.Item.vslot.focusId",
                                                       "CustomSettings.Item.vslot.findChild",
                                                       "CustomSettings.Item.vslot.removeChild" } },
    { ".?AUItemFocusIDFilter@Filters@CustomSettings@Steinberg@@", 0, {} },
    { ".?AVTrackInspectorController@TrackInspector@Project@Steinberg@@", 0x10,
      { "IController.vslot.lookupValue", "IController.vslot.checkCondition", "IController.vslot.getSubController" } },
};

// The track Quick Controls calls (qc.cpp: the track's node under its channel, the QuickControl<n> value proxies): looked
// up in the same scan but judged on their own, so a change there turns off track Quick Controls, not the core.
const SlotUse kTrackQcSlotUses[] = {
    { ".?AVVSTChannel@Steinberg@@",     0x40,  { "IController.vslot.getObject" } },
    { ".?AVPQuickControls@Steinberg@@", 0,     { "QcNode.vslot.removeAll" } },
    { ".?AVPQuickControls@Steinberg@@", 0x40,  { "IController.vslot.lookupValue" } },
    { ".?AVPQuickControls@Steinberg@@", 0x250, { "IQuickControls.vslot.count", "IQuickControls.vslot.getDestination",
                                                 "IQuickControls.vslot.setDestination" } },
    { ".?AVQCValueProxy@Steinberg@@",   0,     { "BindingValue.vslot.getMin", "BindingValue.vslot.getMax" } },
    { ".?AVQCValueProxy@Steinberg@@",   0x10,  { "IValue.vslot.toString", "IValue.vslot.getInt", "IValue.vslot.setInt",
                                                 "IValue.vslot.edit" } },
};

// The track modulator calls (Modulators::Service's IService subobject, the breakout window's context class): looked up in
// the same scan but judged on their own, so a change there turns off the modulator API, not the core.
const SlotUse kModulatorSlotUses[] = {
    { ".?AVService@Modulators@Automation@Steinberg@@", 0x10, { "ModService.vslot.removeModulator",
                                                              "ModService.vslot.moveModulator" } },
    { ".?AVModulatorsUIContext@GUI@Modulators@Automation@Steinberg@@", 0, {} },
};

// Modulation connections (the service's connection calls and its listener): judged on their own, so a change there turns
// off the connection API only.
const SlotUse kModConnSlotUses[] = {
    { ".?AVService@Modulators@Automation@Steinberg@@", 0x10, { "ModService.vslot.addListener", "ModService.vslot.removeListener",
                                                              "ModService.vslot.tryCreateConnection",
                                                              "ModService.vslot.removeConnection",
                                                              "ModService.vslot.updateConnection",
                                                              "ModService.vslot.activateConnection" } },
    { ".?AVService@Modulators@Automation@Steinberg@@", 0x10, { "ModService.vslot.connectionsForSource",
                                                              "ModService.vslot.connectionsForTargetDevice",
                                                              "ModService.vslot.setRootValue",
                                                              "ModService.vslot.getRootValue" } },
};

// Modulation learn (a modulator's output, the service's learn calls): judged on their own, so a change there turns off
// modulatorLearn, not the rest of the modulator API.
const SlotUse kModLearnSlotUses[] = {
    { ".?AVService@Modulators@Automation@Steinberg@@", 0x10, { "ModService.vslot.sourcesOfDevice",
                                                              "ModService.vslot.startLearn",
                                                              "ModService.vslot.stopLearn" } },
    { ".?AVVstCtrlInternalEffect@Steinberg@@", 0x50, { "Instance.vslot.id" } },
};

// Cubase's Modulators panel in a mod canvas (modPanel*): the breakout controller the panel is made of and the Lower Zone
// controller whose list it shows. Judged on their own (with the checks in modPanelAvailable), so a change there turns off
// the panel only.
const SlotUse kModPanelSlotUses[] = {
    { ".?AVModulatorsBreakoutWindowController@GUI@Modulators@Automation@Steinberg@@", 0,
      { "ModulatorsCtrl.vslot.openInOtherPlace", "ModulatorsCtrl.vslot.isInLowerzone", "ModulatorsCtrl.vslot.onCommand" } },
    { ".?AVModulatorsLowerzoneController@GUI@Modulators@Automation@Steinberg@@", 0,
      { "ModulatorsCtrl.vslot.openInOtherPlace", "ModulatorsCtrl.vslot.isInLowerzone", "ModulatorsCtrl.vslot.onCommand" } },
};

// The zone tab view fit's two classes (fitZoneView): looked up in the same scan, never fail the core.
const char* const kZoneViewRtti[] = { ".?AVPlugZoneComponentIPlugView@ZoneComponents@Steinberg@@",
                                      ".?AVContentContainerView@ZoneViews@Steinberg@@" };
// The platform view that hosts a canvas (findUPlugView): same scan, never fails the core.
const char* const kWin32PlugViewRtti = ".?AVWin32PlugView@Platform@UI@Steinberg@@";

int  g_layout = -1;                 // -1 not run, 0 failed, 1 ok
int  g_projectLayout = -1;          // kProjectSlotUses, same scan: -1 not run, 0 failed, 1 ok
uintptr_t g_fnpathIPathVt = 0;      // FNPath's IPath vtable (FNPath + 0x10), from the same scan
uintptr_t g_projectNameVt = 0;      // MRoot's primary vtable, from the same scan; 0: kProjectNameSlotUses failed
uintptr_t g_zoneViewVt[2]{};        // kZoneViewRtti's primary vtables, from the same scan; 0: zone views are not fitted
uintptr_t g_win32PlugViewVt = 0;    // kWin32PlugViewRtti's primary vtable, from the same scan; 0: no UPlugView is found
int  g_trackQcLayout = -1;          // kTrackQcSlotUses, same scan: -1 not run, 0 failed, 1 ok
int  g_modLearnLayout = -1;         // kModLearnSlotUses, same scan
int  g_modConnLayout = -1;          // kModConnSlotUses, same scan
int  g_modLayout = -1;              // kModulatorSlotUses, same scan: -1 not run, 0 failed, 1 ok
uintptr_t g_modServiceVt = 0;       // Service's IService vtable (Service + 0x10), from the same scan
uintptr_t g_modContextVt = 0;       // ModulatorsUIContext's vtable, from the same scan
int  g_modPanelLayout = -1;         // kModPanelSlotUses, same scan: -1 not run, 0 failed, 1 ok
uintptr_t g_breakoutCtrlVt = 0;     // ModulatorsBreakoutWindowController's primary vtable, from the same scan
uintptr_t g_lowerzoneCtrlVt = 0;    // ModulatorsLowerzoneController's primary vtable, from the same scan
uintptr_t g_effInstanceIdFn = 0;    // VstCtrlInternalEffect's IInstance (+0x50) vslot 3 (device id), from the same scan
bool g_modFaulted = false;          // a modulator call into Cubase faulted: the modulator calls are off for the session
int  g_inspectorLayout = -1;        // kInspectorSlotUses, same scan: -1 not run, 0 failed, 1 ok
uintptr_t g_inspectorVt[std::size(kInspectorSlotUses)]{};   // their vtables, from the same scan
std::string g_layoutWhy;
uintptr_t g_fobjRemoveDepFn = 0;    // FObject::removeDependent, set only when it is the verified stub (see below)
int  g_detachProbe = -1;            // -1 not run, 0 failed, 1 ok (probeDetach + probeCancel); run once, a failure stays for the session
std::atomic<bool> g_cancelOk{ false };   // probeCancel() passed: cancelDeferredUpdates() may run (any thread)

// removeDependentSafe() calls FObject::removeDependent with this == nullptr, which holds only for the leaf stub of
// 16.0.5.174 (0x3b89d70) that forwards (this, dep) to gUpdateHandler without reading `this`
// Another build must show the same code before it is used that way.
// The call also relies on UpdateHandler::removeDependent skipping a null object (0x3b8bad0) and then removing `dep`
// from the shards, and on it zeroing the dep in a dispatch already in flight (0x3b8bd93..0x3b8be8f, read from the code
// only, not probed); probeDetach() checks the null skip and the removal on one shard on the live handler.
bool isRemoveDependentStub(uintptr_t fn)
{
    //   mov r9,rcx / mov rcx,[rip+gUpdateHandler] / test rcx,rcx / je ret / mov rax,[rcx] / mov r8,rdx /
    //   mov rdx,r9 / jmp [rax+0x20] / ret
    static const uint8_t kStub[] = { 0x4C, 0x8B, 0xC9, 0x48, 0x8B, 0x0D, 0, 0, 0, 0, 0x48, 0x85, 0xC9, 0x74, 0x0D,
                                     0x48, 0x8B, 0x01, 0x4C, 0x8B, 0xC2, 0x49, 0x8B, 0xD1, 0x48, 0xFF, 0x60, 0x20, 0xC3 };
    uint8_t code[sizeof kStub];
    if (!hooks::safeCopy((const void*)fn, code, sizeof code)) return false;
    for (size_t i = 0; i < sizeof kStub; ++i)
        if ((i < 6 || i > 9) && code[i] != kStub[i]) return false;     // bytes 6..9: the rip-relative gUpdateHandler
    return true;
}

bool sehIsTypeOf(void* o, int slot, const char* cls, bool& faulted)
{
    faulted = false;
    __try { return vcall<bool>(o, slot, cls, true); }
    __except (EXCEPTION_EXECUTE_HANDLER) { faulted = true; return false; }
}

bool isTypeOfImpl(void* o, const char* cls, bool& validVtable)
{
    validVtable = false;
    if (!o || !cls) return false;
    int slot = O("FObject.vslot.isTypeOf");
    if (slot <= 0) return false;
    uintptr_t vp = 0, fn = 0;
    if (!hooks::safeCopy(o, &vp, sizeof vp) || !vp) return false;
    if (!hooks::safeCopy((const void*)(vp + 8 * (size_t)slot), &fn, sizeof fn) || !hooks::isCodeAddr(fn)) return false;
    bool faulted = false;
    bool ok = sehIsTypeOf(o, slot, cls, faulted);
    validVtable = !faulted;
    return ok;
}

// Each use against its vtable (`vts[i]` for `uses[i]`): "" when all hold, else what failed. `checked` counts the uses.
std::string checkSlotUses(const SlotUse* uses, const uintptr_t* vts, size_t count, size_t& checked)
{
    std::string bad;
    auto fail = [&](const std::string& s) { if (!bad.empty()) bad += "; "; bad += s; };
    checked = 0;
    for (size_t i = 0; i < count; ++i) {
        const auto& u = uses[i];
        if (!vts[i]) { fail(std::string("no vtable for ") + u.rtti + "+" + std::to_string(u.colOff)); continue; }
        size_t slots = hooks::vtableSlots(vts[i]);
        if (!u.offs[0]) {
            ++checked;
            if (slots == 0) fail(std::string("empty vtable for ") + u.rtti);
            continue;
        }
        for (const char* on : u.offs) {
            if (!on) break;
            int v = O(on);
            ++checked;
            if (!strcmp(on, "UValueContainer.primarySlots")) {
                if ((size_t)v != slots) fail(std::string(on) + "=" + std::to_string(v) + " but vtable has " + std::to_string(slots));
                continue;
            }
            if (v < 0 || (size_t)v >= slots) { fail(std::string(on) + "=" + std::to_string(v) + " outside vtable (" + std::to_string(slots) + " slots)"); continue; }
            uintptr_t fn = *(const uintptr_t*)(vts[i] + 8 * (size_t)v);
            uint8_t b0 = *(const uint8_t*)fn;
            if (!hooks::isCodeAddr(fn) || b0 == 0x00 || b0 == 0xCC) {
                fail(std::string(on) + " slot does not hold a function");
            } else if (!strcmp(on, "FObject.vslot.removeDependent")) {
                if (isRemoveDependentStub(fn)) g_fobjRemoveDepFn = fn;
                else CU_LOGW("FObject::removeDependent is not the verified stub: model listeners cannot be detached safely");
            }
        }
    }
    return bad;
}

bool verifyLayout()
{
    if (g_layout >= 0) return g_layout == 1;
    // One pass over the image for both tables; the project rows are reported apart and never fail the core.
    constexpr size_t kMain = std::size(kSlotUses), kProject = std::size(kProjectSlotUses), kZone = std::size(kZoneViewRtti);
    constexpr size_t kInspector = std::size(kInspectorSlotUses), kTrackQc = std::size(kTrackQcSlotUses);
    constexpr size_t kMod = std::size(kModulatorSlotUses), kModLearn = std::size(kModLearnSlotUses);
    constexpr size_t kModConn = std::size(kModConnSlotUses), kModPanel = std::size(kModPanelSlotUses);
    constexpr size_t kName = std::size(kProjectNameSlotUses);
    std::vector<std::pair<std::string, uint32_t>> specs;
    specs.reserve(kMain + kProject + kZone + 1 + kInspector + kTrackQc + kMod + kModLearn + kModConn + kModPanel + kName);
    for (auto& u : kSlotUses) specs.emplace_back(u.rtti, u.colOff);
    for (auto& u : kProjectSlotUses) specs.emplace_back(u.rtti, u.colOff);
    for (const char* n : kZoneViewRtti) specs.emplace_back(n, 0u);
    specs.emplace_back(kWin32PlugViewRtti, 0u);
    for (auto& u : kInspectorSlotUses) specs.emplace_back(u.rtti, u.colOff);
    for (auto& u : kTrackQcSlotUses) specs.emplace_back(u.rtti, u.colOff);
    for (auto& u : kModulatorSlotUses) specs.emplace_back(u.rtti, u.colOff);
    for (auto& u : kModLearnSlotUses) specs.emplace_back(u.rtti, u.colOff);
    for (auto& u : kModConnSlotUses) specs.emplace_back(u.rtti, u.colOff);
    for (auto& u : kModPanelSlotUses) specs.emplace_back(u.rtti, u.colOff);
    for (auto& u : kProjectNameSlotUses) specs.emplace_back(u.rtti, u.colOff);
    auto vts = hooks::vtablesOf(specs);

    {
        const size_t at = kMain + kProject + kZone + 1 + kInspector + kTrackQc + kMod + kModLearn + kModConn + kModPanel;
        size_t checkedN = 0;
        std::string badN = checkSlotUses(kProjectNameSlotUses, vts.data() + at, kName, checkedN);
        if (badN.empty()) g_projectNameVt = vts[at];
        if (badN.empty()) CU_LOGI("project name: %zu vtable slot uses verified", checkedN);
        else CU_LOGW("project name: layout check failed, unavailable this session: %s", badN.c_str());
    }

    {
        const size_t at = kMain + kProject + kZone + 1 + kInspector + kTrackQc + kMod + kModLearn + kModConn;
        size_t checkedP = 0;
        std::string badP = checkSlotUses(kModPanelSlotUses, vts.data() + at, kModPanel, checkedP);
        g_modPanelLayout = badP.empty() ? 1 : 0;
        g_breakoutCtrlVt = vts[at];
        g_lowerzoneCtrlVt = vts[at + 1];
        if (badP.empty()) CU_LOGI("modulators panel: %zu vtable slot uses verified", checkedP);
        else CU_LOGW("modulators panel: layout check failed, unavailable this session: %s", badP.c_str());
    }

    {
        const size_t at = kMain + kProject + kZone + 1 + kInspector + kTrackQc;
        size_t checkedM = 0;
        std::string badM = checkSlotUses(kModulatorSlotUses, vts.data() + at, kMod, checkedM);
        g_modLayout = badM.empty() ? 1 : 0;
        g_modServiceVt = vts[at];
        g_modContextVt = vts[at + 1];
        if (badM.empty()) CU_LOGI("track modulators: %zu vtable slot uses verified", checkedM);
        else CU_LOGW("track modulators: layout check failed, unavailable this session: %s", badM.c_str());
    }

    {
        const size_t at = kMain + kProject + kZone + 1 + kInspector + kTrackQc + kMod;
        size_t checkedL = 0;
        std::string badL = checkSlotUses(kModLearnSlotUses, vts.data() + at, kModLearn, checkedL);
        g_modLearnLayout = badL.empty() ? 1 : 0;
        if (badL.empty()) g_effInstanceIdFn = *(const uintptr_t*)(vts[at + 1] + 8 * (size_t)O("Instance.vslot.id"));
        if (badL.empty()) CU_LOGI("modulation learn: %zu vtable slot uses verified", checkedL);
        else CU_LOGW("modulation learn: layout check failed, unavailable this session: %s", badL.c_str());
    }

    {
        const size_t at = kMain + kProject + kZone + 1 + kInspector + kTrackQc + kMod + kModLearn;
        size_t checkedC = 0;
        std::string badC = checkSlotUses(kModConnSlotUses, vts.data() + at, kModConn, checkedC);
        g_modConnLayout = badC.empty() ? 1 : 0;
        if (badC.empty()) CU_LOGI("modulation connections: %zu vtable slot uses verified", checkedC);
        else CU_LOGW("modulation connections: layout check failed, unavailable this session: %s", badC.c_str());
    }

    {
        const size_t at = kMain + kProject + kZone + 1 + kInspector;
        size_t checkedQ = 0;
        std::string badQ = checkSlotUses(kTrackQcSlotUses, vts.data() + at, kTrackQc, checkedQ);
        g_trackQcLayout = badQ.empty() ? 1 : 0;
        if (badQ.empty()) CU_LOGI("track quick controls: %zu vtable slot uses verified", checkedQ);
        else CU_LOGW("track quick controls: layout check failed, unavailable this session: %s", badQ.c_str());
    }

    {
        const size_t at = kMain + kProject + kZone + 1;
        size_t checkedI = 0;
        std::string badI = checkSlotUses(kInspectorSlotUses, vts.data() + at, kInspector, checkedI);
        for (size_t i = 0; i < kInspector; ++i) g_inspectorVt[i] = vts[at + i];
        g_inspectorLayout = badI.empty() ? 1 : 0;
        if (badI.empty()) CU_LOGI("inspector sections: %zu vtable slot uses verified", checkedI);
        else CU_LOGW("inspector sections: layout check failed, unavailable this session: %s", badI.c_str());
    }

    for (size_t i = 0; i < kZone; ++i) g_zoneViewVt[i] = vts[kMain + kProject + i];
    if (!g_zoneViewVt[0] || !g_zoneViewVt[1])
        CU_LOGW("zone view: PlugZoneComponentIPlugView / ContentContainerView vtable not found, zone views are not fitted");
    g_win32PlugViewVt = vts[kMain + kProject + kZone];
    if (!g_win32PlugViewVt) CU_LOGW("lowerZone: Win32PlugView vtable not found");

    size_t projectChecked = 0;
    std::string projectBad = checkSlotUses(kProjectSlotUses, vts.data() + kMain, kProject, projectChecked);
    g_projectLayout = projectBad.empty() ? 1 : 0;
    for (size_t i = 0; i < kProject; ++i)
        if (!strcmp(kProjectSlotUses[i].rtti, ".?AVFNPath@Steinberg@@") && kProjectSlotUses[i].colOff == 0x10)
            g_fnpathIPathVt = vts[kMain + i];
    if (projectBad.empty()) CU_LOGI("projectDir: %zu vtable slot uses verified", projectChecked);
    else CU_LOGW("projectDir: layout check failed, it answers 0 this session: %s", projectBad.c_str());

    size_t checked = 0;
    std::string bad = checkSlotUses(kSlotUses, vts.data(), kMain, checked);
    g_layout = bad.empty() ? 1 : 0;
    g_layoutWhy = bad;
    if (bad.empty()) CU_LOGI("layout check: %zu vtable slot uses verified", checked);
    else CU_LOGE("layout check failed: %s", bad.c_str());
    return g_layout == 1;
}
} // namespace

bool isTypeOfCached(void* o, const char* cls)
{
    if (!o || !cls) return false;
    static std::map<uintptr_t, std::map<std::string, bool, std::less<>>> seen;
    uintptr_t vp = 0;
    if (!hooks::safeCopy(o, &vp, sizeof vp) || !vp) return false;
    if (auto vit = seen.find(vp); vit != seen.end()) {
        std::string_view sv(cls);
        if (auto it = vit->second.find(sv); it != vit->second.end()) return it->second;
    }
    bool validVtable = false;
    bool ok = isTypeOfImpl(o, cls, validVtable);
    if (validVtable) seen[vp].emplace(std::string(cls), ok);
    return ok;
}

bool guard(void* o, const char* cls)
{
    if (!o || !cls) return false;
    if (isTypeOfCached(o, cls)) return true;
    static std::map<uintptr_t, std::map<std::string, bool, std::less<>>> logged;
    uintptr_t vp = 0;
    if (hooks::safeCopy(o, &vp, sizeof vp) && vp) {
        auto& byCls = logged[vp];
        std::string_view sv(cls);
        if (byCls.find(sv) == byCls.end()) {
            byCls.emplace(std::string(sv), true);
            CU_LOGE("layout guard: %p is %s, not a %s - offsets for it are not used",
                    o, hooks::rttiNameOf(o).c_str(), cls);
        }
    }
    return false;
}

bool ready()
{
    std::string m;
    return sym::allResolved(kRequired, std::size(kRequired), m) && sym::trusted() && verifyLayout();
}

std::string missing()
{
    std::string m;
    if (!sym::allResolved(kRequired, std::size(kRequired), m)) return "unresolved: " + m;
    if (!sym::trusted()) return sym::trustNote();
    if (!verifyLayout()) return "layout check failed: " + g_layoutWhy;
    return {};
}

// ---------------------------------------------------------------- objects
bool isTypeOf(void* o, const char* cls)
{
    bool valid = false;
    return isTypeOfImpl(o, cls, valid);
}

std::string nodeName(void* n)
{
    // FNode +0x18 is an FString.
    return n ? fstringText((char*)n + 0x18) : std::string();
}

// Reads the buffer directly: FString's text8()/text16() convert in place and
// would reallocate Cubase-owned storage on every call.
std::string fstringText(void* fstr)
{
    if (!fstr) return {};
    void* buf = at(fstr, O("FString.buffer"));
    uint32_t flags = at<uint32_t>(fstr, O("FString.flags"));
    uint32_t len = flags & 0x3FFFFFFF;
    if (!buf || !len) return {};
    if (flags & 0x40000000) return narrow(std::wstring((const wchar_t*)buf, len));
    // 8-bit FStrings are in the ANSI code page (that is what Cubase's own text16() assumes)
    int wn = MultiByteToWideChar(CP_ACP, 0, (const char*)buf, (int)len, nullptr, 0);
    std::wstring w(wn, L'\0');
    if (wn) MultiByteToWideChar(CP_ACP, 0, (const char*)buf, (int)len, w.data(), wn);
    return narrow(w);
}

int nodeChildCount(void* n) { return n ? vcall<int32_t>(n, O("FNode.vslot.countChildren")) : 0; }
void* nodeChild(void* n, int i) { return n ? vcall<void*>(n, O("FNode.vslot.getChild"), (int32_t)i) : nullptr; }

// ---------------------------------------------------------------- skin
void* uiWizard()
{
    auto f = sym::fn<void* (__fastcall*)()>("UIWizard::instance");
    return f ? f() : nullptr;
}

std::vector<std::string> templateNames(const char* xml)
{
    std::vector<std::string> out;
    std::string s = xml ? xml : "";
    for (size_t p = s.find("<template"); p != std::string::npos; p = s.find("<template", p + 9)) {
        size_t e = s.find('>', p), q = s.find("name=\"", p);
        if (q == std::string::npos || q > e) continue;
        q += 6;
        size_t z = s.find('"', q);
        if (z != std::string::npos) out.push_back(s.substr(q, z - q));
    }
    return out;
}

bool skinAddXml(const char* utf8)
{
    // UIWizard::addXml returns void and silently skips the merge on a parse error,
    // so success is judged by the templates the fragment declares being present.
    auto f = sym::fn<void(__fastcall*)(void*, const char*)>("UIWizard::addXml");
    void* w = uiWizard();
    if (!f || !w || !utf8) return false;
    f(w, utf8);
    for (auto& t : templateNames(utf8)) if (!skinHasTemplate(t.c_str())) return false;
    return true;
}

bool skinHasTemplate(const char* name)
{
    auto f = sym::fn<void* (__fastcall*)(void*, const char*)>("UIDescription::findTemplate");
    void* w = uiWizard();
    if (!f || !w) return false;
    void* impl = at(w, 0x10);
    void* desc = impl ? at(impl, 0x40) : nullptr;
    return desc && f(desc, name) != nullptr;
}

void skinDefineCondition(const char* name)
{
    auto f = sym::fn<void(__fastcall*)(void*, const char*)>("UIWizard::defineCondition");
    if (void* w = uiWizard(); f && w) f(w, name);
}

void* skinCreateView(const char* templateName, void* ictrl)
{
    void* w = uiWizard();
    if (!w) return nullptr;
    return vcall<void*>(w, O("UIWizard.vslot.createView"), templateName, ictrl, (void*)nullptr);
}

bool registerNamedView(const char* name, void* (*factory)(void*, void*))
{
    auto f = sym::fn<bool(__fastcall*)(const char*, void* (*)(void*, void*))>("UIWizard::registerNamedView");
    return f && f(name, factory);
}

// ---------------------------------------------------------------- zones
void* zoneRegistry()
{
    auto f = sym::fn<void* (__fastcall*)(bool)>("ProviderRegistry::instance");
    void* pr = f ? f(true) : nullptr;
    return pr ? (char*)pr + 0x10 : nullptr;
}

namespace {
constexpr const char* kPathEntryRtti = ".?AUPathEntry@ZoneComponents@Steinberg@@";

// A PathEntry's name (MSVC std::string at +name: buffer or pointer, size, capacity).
bool pathEntryName(void* e, int nameOff, std::string& out)
{
    struct { union { char buf[16]; const char* ptr; }; size_t size, cap; } s{};
    if (!hooks::safeCopy((char*)e + nameOff, &s, sizeof s) || s.size > 256) return false;
    out.resize(s.size);
    return s.size == 0 || hooks::safeCopy(s.cap >= 16 ? s.ptr : s.buf, out.data(), s.size);
}

void* pathEntryChild(void* e, int nameOff, int childrenOff, std::string_view name)
{
    void* v[2]{};
    if (!hooks::safeCopy((char*)e + childrenOff, v, sizeof v) || !v[0] || v[1] < v[0]) return nullptr;
    size_t n = ((char*)v[1] - (char*)v[0]) / sizeof(void*);
    for (size_t i = 0; i < n && i < 4096; ++i) {
        void* c = nullptr;
        std::string cn;
        if (!hooks::safeCopy((void**)v[0] + i, &c, sizeof c) || !c) continue;
        if (hooks::rttiNameOf(c) != kPathEntryRtti || !pathEntryName(c, nameOff, cn)) continue;
        if (cn == name) return c;
    }
    return nullptr;
}

bool sehWriteInt(void* p, int32_t v)
{
    __try { *(volatile int32_t*)p = v; return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
} // namespace

int zoneNodeNoTab(const char* path)
{
    int rootOff = O("ProviderRegistry.root"), nameOff = O("PathEntry.name"), flagsOff = O("PathEntry.flags"),
        creatorOff = O("PathEntry.creator"), childrenOff = O("PathEntry.children");
    if (!path || !sym::trusted() || rootOff <= 0 || nameOff <= 0 || flagsOff <= 0 || creatorOff <= 0 || childrenOff <= 0)
        return -1;
    void* reg = zoneRegistry();
    if (!reg) return -1;
    void* e = (char*)reg - 0x10 + rootOff;
    if (hooks::rttiNameOf(e) != kPathEntryRtti) return -1;
    for (std::string_view rest = path; !rest.empty();) {
        size_t c = rest.find(':');
        e = pathEntryChild(e, nameOff, childrenOff, rest.substr(0, c));
        if (!e) return 0;
        rest = c == std::string_view::npos ? std::string_view{} : rest.substr(c + 1);
    }
    void* creator = nullptr;
    int32_t flags = 0;
    if (!hooks::safeCopy((char*)e + creatorOff, &creator, sizeof creator) ||
        !hooks::safeCopy((char*)e + flagsOff, &flags, sizeof flags))
        return -1;
    if (creator) return 2;                                 // a registered entry: its own desc decides
    if (flags == 1) return 1;
    return sehWriteInt((char*)e + flagsOff, 1) ? 1 : -1;
}

namespace {
constexpr const char* kCreatorRtti = ".?AVPlugZoneComponentCreator@ZoneComponents@Steinberg@@";
constexpr const char* kObserverInfoRtti = ".?AUPlugZoneObserverInfo@PlugZoneComponentCreator@ZoneComponents@Steinberg@@";
constexpr size_t kMaxObserved = 64;         // views one creator listens to: its tab, shown in each project window

// Where obj sits inside its complete object: the offset field of the object locator behind its vtable (0 = primary base).
bool colOffsetOf(const void* obj, uint32_t& off)
{
    const auto& img = hooks::host();
    uintptr_t vt = 0, col = 0;
    uint32_t c[6];
    if (!hooks::safeCopy(obj, &vt, sizeof vt) || !vt || !hooks::safeCopy((const void*)(vt - 8), &col, sizeof col) ||
        col < img.base || col >= img.base + img.size || !hooks::safeCopy((const void*)col, c, sizeof c) || c[0] != 1)
        return false;
    off = c[1];
    return true;
}

struct Fault {
    DWORD code = 0;
    const void* at = nullptr;
};

int recordFault(EXCEPTION_POINTERS* ep, Fault* f)
{
    f->code = ep->ExceptionRecord->ExceptionCode;
    f->at = ep->ExceptionRecord->ExceptionAddress;
    return EXCEPTION_EXECUTE_HANDLER;
}

bool sehRemoveListener(void(__fastcall* f)(void*, void*), void* view, void* listener, Fault* fault)
{
    __try { f(view, listener); return true; } __except (recordFault(GetExceptionInformation(), fault)) { return false; }
}

// UView::removeViewListener(view, listener). False, logged, without the symbol or when the call faulted.
bool viewRemoveListener(void* view, void* listener)
{
    auto f = sym::fn<void(__fastcall*)(void*, void*)>("UView::removeViewListener");
    if (!f) {
        CU_LOGW("UView::removeViewListener is not resolved: the zone creator's view listener stays on view %p", view);
        return false;
    }
    Fault fault;
    if (sehRemoveListener(f, view, listener, &fault)) return true;
    CU_LOGW("UView::removeViewListener(view %p, listener %p) faulted: exception %08lx at %s", view, listener, fault.code,
            watchdog::describe(fault.at).c_str());
    return false;
}

// The creator Cubase made for the registered zone path (the PathEntry's ICreator, which sits at iCreator inside it) and its
// IViewListener sub-object, verified per object by RTTI and object locator, trusted offsets only. False when there is none or
// the types are not the layout this was written for (logged).
bool findZoneCreator(const char* path, void*& creator, void*& listener)
{
    int rootOff = O("ProviderRegistry.root"), nameOff = O("PathEntry.name"), creatorOff = O("PathEntry.creator"),
        childrenOff = O("PathEntry.children"), iCreatorOff = O("PlugZoneComponentCreator.iCreator"),
        listenerOff = O("PlugZoneComponentCreator.viewListener");
    if (!path || !sym::trusted() || rootOff <= 0 || nameOff <= 0 || creatorOff <= 0 || childrenOff <= 0 || iCreatorOff <= 0 ||
        listenerOff <= iCreatorOff)
        return false;
    void* reg = zoneRegistry();
    if (!reg) return false;
    void* e = (char*)reg - 0x10 + rootOff;
    if (hooks::rttiNameOf(e) != kPathEntryRtti) return false;
    for (std::string_view rest = path; !rest.empty();) {
        size_t c = rest.find(':');
        e = pathEntryChild(e, nameOff, childrenOff, rest.substr(0, c));
        if (!e) return false;
        rest = c == std::string_view::npos ? std::string_view{} : rest.substr(c + 1);
    }
    void* icreator = nullptr;
    if (!hooks::safeCopy((char*)e + creatorOff, &icreator, sizeof icreator) || !icreator) return false;
    void* lis = (char*)icreator + (listenerOff - iCreatorOff);
    uint32_t atCreator = 0, atListener = 0;
    if (hooks::rttiNameOf(icreator) != kCreatorRtti || hooks::rttiNameOf(lis) != kCreatorRtti ||
        !colOffsetOf(icreator, atCreator) || !colOffsetOf(lis, atListener) ||
        (int)atCreator != iCreatorOff || (int)atListener != listenerOff) {
        CU_LOGW("zone creator %p at '%s' is %s (+0x%x), its listener slot %s (+0x%x): not the layout this was written for",
                icreator, path, hooks::rttiNameOf(icreator).c_str(), atCreator, hooks::rttiNameOf(lis).c_str(), atListener);
        return false;
    }
    creator = (char*)icreator - iCreatorOff;
    listener = lis;
    return true;
}

// The creator's observer entries: the view its listener is on and what createView returned for it. False when the list does
// not look like a std::vector of PlugZoneObserverInfo (logged); nothing is read from a view.
struct Observed {
    void* view;
    void* out;
};

bool zoneObserved(const char* path, void* creator, std::vector<Observed>& out)
{
    int obsOff = O("PlugZoneComponentCreator.observers"), viewOff = O("PlugZoneObserverInfo.view"),
        outOff = O("PlugZoneObserverInfo.out");
    void* v[3]{};
    if (obsOff <= 0 || viewOff <= 0 || outOff <= 0 || !hooks::safeCopy((char*)creator + obsOff, v, sizeof v)) return false;
    if ((char*)v[1] < (char*)v[0] || (char*)v[2] < (char*)v[1] || ((uintptr_t)v[0] & 7) ||
        (size_t)((char*)v[1] - (char*)v[0]) / sizeof(void*) > kMaxObserved) {
        CU_LOGW("zone creator %p at '%s': observer list %p..%p..%p is not what this was written for", creator, path, v[0],
                v[1], v[2]);
        return false;
    }
    size_t n = (size_t)((char*)v[1] - (char*)v[0]) / sizeof(void*);
    std::vector<Observed> seen;
    for (size_t i = 0; i < n; ++i) {
        void* info = nullptr;
        Observed o{};
        if (!hooks::safeCopy((void**)v[0] + i, &info, sizeof info) || !info || hooks::rttiNameOf(info) != kObserverInfoRtti ||
            !hooks::safeCopy((char*)info + viewOff, &o.view, sizeof o.view) ||
            !hooks::safeCopy((char*)info + outOff, &o.out, sizeof o.out)) {
            CU_LOGW("zone creator %p at '%s': observer entry %zu (%p) is %s, not a PlugZoneObserverInfo", creator, path, i, info,
                    info ? hooks::rttiNameOf(info).c_str() : "null");
            return false;
        }
        if (o.view) seen.push_back(o);
    }
    out.swap(seen);
    return true;
}
} // namespace

ZoneDetach zoneDetachCreator(const char* path, const std::function<bool(void* view, void* out)>& alive)
{
    ZoneDetach r;
    void* creator = nullptr;
    void* listener = nullptr;
    std::vector<Observed> views;
    if (!findZoneCreator(path, creator, listener) || !zoneObserved(path, creator, views)) return r;
    r.layout = true;
    r.observed = (int)views.size();
    for (const Observed& o : views) {
        if (!alive || !alive(o.view, o.out)) {
            ++r.skipped;
            CU_LOGW("zone creator %p at '%s': view %p (createView returned %p) is not proven alive, its listener stays", creator,
                    path, o.view, o.out);
        } else if (viewRemoveListener(o.view, listener)) {
            ++r.detached;
        } else {
            ++r.failed;
        }
    }
    return r;
}

// ---------------------------------------------------------------- project
void* activeRoot()
{
    auto pp = (void**)sym::get("gProject");
    if (!pp || !*pp || !guard(*pp, "MProject")) return nullptr;
    void* root = at(*pp, O("MProject.activeRoot"));
    return guard(root, "MRoot") ? root : nullptr;
}

static void* sehProjectPath(void* iproject, int slot, bool* faulted = nullptr)
{
    __try { return vcall<void*>(iproject, slot); }
    __except (EXCEPTION_EXECUTE_HANDLER) { if (faulted) *faulted = true; return nullptr; }
}

static bool hasProjectFileExt(const std::wstring& name)
{
    size_t dot = name.rfind(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring ext = name.substr(dot);
    for (wchar_t& c : ext) if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
    return ext == L".cpr" || ext == L".npr" || ext == L".bak";
}

bool activeProjectDir(std::string& out)
{
    out.clear();
    if (!sym::trusted() || !verifyLayout() || g_projectLayout != 1) return false;
    void* root = activeRoot();
    if (!root) return false;
    int ifaceOff = O("MRoot.projectIface");
    int slot     = O("IProject.vslot.getPath");
    int subOff   = O("FNPath.ipathSubobj");
    int dirOff   = O("FNPath.dir");
    int nameOff  = O("FNPath.name");
    if (ifaceOff <= 0 || slot <= 0 || subOff < 0 || dirOff <= 0 || nameOff <= 0) return false;

    // The scan's FNPath + 0x10 vtable is the IPath one only while the subobject sits there.
    if (subOff != 0x10) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            CU_LOGW("projectDir: FNPath.ipathSubobj is 0x%x, not the 0x10 the startup scan checked - it answers 0", subOff);
        }
        return false;
    }
    uintptr_t fnpathIPathVt = g_fnpathIPathVt;
    if (!fnpathIPathVt) return false;

    void* ipath = sehProjectPath((char*)root + ifaceOff, slot);
    if (!ipath) return false;
    void* ipathVt = nullptr;
    if (!hooks::safeCopy(ipath, &ipathVt, sizeof ipathVt) || (uintptr_t)ipathVt != fnpathIPathVt)
        return false;
    void* fnpath = (char*)ipath - subOff;
    if (!guard(fnpath, "FNPath")) return false;

    // FNPath splits paths into parent directory (+0xC8) and leaf name (+0x18).
    std::string dirPart  = fstringText((char*)fnpath + dirOff);
    std::string namePart = fstringText((char*)fnpath + nameOff);
    if (dirPart.empty() && namePart.empty()) return false;

    std::wstring wDir = widen(dirPart);
    std::wstring wName = widen(namePart);
    for (wchar_t& ch : wDir) if (ch == L'/') ch = L'\\';
    for (wchar_t& ch : wName) if (ch == L'/') ch = L'\\';

    std::filesystem::path p;
    if (!wDir.empty()) {
        std::filesystem::path dp(wDir);
        if (!dp.is_absolute()) return false;
        if (wName.empty() || hasProjectFileExt(wName)) {
            // Saved project file (.cpr/.npr/.bak) or directory-only FNPath: dirPart is already
            // the project folder; avoid unnecessary UI-thread filesystem stalls.
            p = std::move(dp);
        } else {
            // Ambiguous leaf (folder name without trailing slash, or unsaved extensionless file):
            // include wName only if it actually exists as a directory on disk.
            std::wstring full = wDir;
            if (full.back() != L'\\') full += L'\\';
            full += wName;
            DWORD attr = GetFileAttributesW(full.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY))
                p = std::filesystem::path(full);
            else
                p = std::move(dp);
        }
    } else {
        std::filesystem::path np(wName);
        if (!np.is_absolute()) return false;
        if (hasProjectFileExt(wName)) {
            p = np.parent_path();
        } else {
            DWORD attr = GetFileAttributesW(wName.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY))
                p = std::move(np);
            else
                return false;
        }
    }

    std::wstring dir = p.lexically_normal().wstring();
    while (dir.size() > 3 && dir.back() == L'\\') dir.pop_back();
    out = narrow(dir);
    return !out.empty();
}

// ---------------------------------------------------------------- per-project data (projectdata.cpp)
namespace {
bool projectReadsOk()
{
    return sym::trusted() && verifyLayout() && g_projectLayout == 1 && g_fnpathIPathVt && O("FNPath.ipathSubobj") == 0x10;
}

} // namespace

// An FNPath (checked by its IPath vtable at +0x10 and its class) split into its parent directory and leaf name.
bool fnpathFile(void* fnpath, std::wstring& path)
{
    path.clear();
    if (!fnpath || !projectReadsOk()) return false;
    void* vt = nullptr;
    if (!hooks::safeCopy((char*)fnpath + 0x10, &vt, sizeof vt) || (uintptr_t)vt != g_fnpathIPathVt) return false;
    if (!guard(fnpath, "FNPath")) return false;
    int dirOff = O("FNPath.dir"), nameOff = O("FNPath.name");
    if (dirOff <= 0 || nameOff <= 0) return false;
    std::wstring dir = widen(fstringText((char*)fnpath + dirOff));
    std::wstring name = widen(fstringText((char*)fnpath + nameOff));
    for (wchar_t& c : dir) if (c == L'/') c = L'\\';
    for (wchar_t& c : name) if (c == L'/') c = L'\\';
    if (dir.empty() || name.empty() || !std::filesystem::path(dir).is_absolute()) return false;
    if (dir.back() != L'\\') dir += L'\\';
    path = dir + name;
    return true;
}

static void* projectPathObject(void* root)
{
    if (!projectReadsOk()) return nullptr;
    int ifaceOff = O("MRoot.projectIface"), slot = O("IProject.vslot.getPath");
    if (!root || ifaceOff <= 0 || slot <= 0) return nullptr;
    void* ipath = sehProjectPath((char*)root + ifaceOff, slot);
    void* vt = nullptr;
    if (!ipath || !hooks::safeCopy(ipath, &vt, sizeof vt) || (uintptr_t)vt != g_fnpathIPathVt) return nullptr;
    return (char*)ipath - 0x10;
}

void* activeProjectPathObject() { return projectPathObject(activeRoot()); }

bool projectFile(void* root, std::wstring& path)
{
    path.clear();
    std::wstring p;
    if (!fnpathFile(projectPathObject(root), p) || !hasProjectFileExt(p)) return false;
    size_t dot = p.rfind(L'.');
    std::wstring ext = p.substr(dot);
    for (wchar_t& c : ext) if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
    if (ext == L".bak") return false;                       // an auto-save opened as is: not a project file of its own
    path = std::move(p);
    return true;
}

bool activeProjectFile(std::wstring& path) { return projectFile(activeRoot(), path); }

ProjectPath activeProjectPath(std::wstring& path)
{
    if (activeProjectFile(path)) return ProjectPath::File;
    void* root = projectReadsOk() ? activeRoot() : nullptr;
    int ifaceOff = O("MRoot.projectIface"), slot = O("IProject.vslot.getPath");
    int dirOff = O("FNPath.dir"), nameOff = O("FNPath.name");
    if (!root || ifaceOff <= 0 || slot <= 0 || dirOff <= 0 || nameOff <= 0) return ProjectPath::Unknown;
    bool faulted = false;
    if (!sehProjectPath((char*)root + ifaceOff, slot, &faulted)) return faulted ? ProjectPath::Unknown : ProjectPath::None;
    void* fnpath = activeProjectPathObject();
    if (!fnpath || !guard(fnpath, "FNPath")) return ProjectPath::Unknown;
    // A saved project's path has a folder and a name with an extension.
    return fstringText((char*)fnpath + dirOff).empty() || !hasProjectFileExt(widen(fstringText((char*)fnpath + nameOff)))
        ? ProjectPath::None : ProjectPath::Unknown;
}

// Copies what Cubase's getName returns (borrowed; the next call for any project can overwrite it) into buf. The length
// without the NUL; 0: no name, longer than buf, or a fault.
static size_t sehProjectName(void* root, int slot, wchar_t* buf, size_t cap)
{
    __try {
        const wchar_t* s = vcall<const wchar_t*>(root, slot);
        for (size_t n = 0; s && n < cap; ++n)
            if (!(buf[n] = s[n])) return n;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
    return 0;
}

bool projectName(void* root, std::wstring& name)
{
    name.clear();
    const int slot = O("MRoot.vslot.getName");
    uintptr_t vt = 0;
    if (!root || slot <= 0 || !projectReadsOk() || !g_projectNameVt || !hooks::safeCopy(root, &vt, sizeof vt) ||
        vt != g_projectNameVt) return false;
    wchar_t buf[1024];
    const size_t n = sehProjectName(root, slot, buf, std::size(buf));
    name.assign(buf, n);
    return n > 0;
}

DocKind documentKind(void* doc, void** rootOut)
{
    if (rootOut) *rootOut = nullptr;
    int rd = O("MRoot.document"), dr = O("PArrangement.root");
    if (!doc || rd <= 0 || dr <= 0 || !projectReadsOk() || !isTypeOfCached(doc, "PArrangement")) return DocKind::Unknown;
    void* root = activeRoot();
    void* d = nullptr;
    if (!root || !hooks::safeCopy((char*)root + rd, &d, sizeof d)) return DocKind::Unknown;
    if (d == doc) return DocKind::Active;
    void* r = nullptr;
    if (!hooks::safeCopy((char*)doc + dr, &r, sizeof r)) return DocKind::Unknown;
    if (rootOut) *rootOut = r;
    if (!r) return DocKind::Copy;
    return isTypeOfCached(r, "MRoot") ? DocKind::OtherProject : DocKind::Unknown;
}

static bool sehListContains(void* list, int slot, void* root)
{
    __try { return vcall<bool>(list, slot, root); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool projectOpen(void* root)
{
    int listOff = O("MProject.projectList"), slot = O("MProjectList.vslot.contains");
    auto pp = (void**)sym::get("gProject");
    if (!root || listOff <= 0 || slot <= 0 || !projectReadsOk() || !pp || !*pp || !guard(*pp, "MProject")) return false;
    return sehListContains((char*)*pp + listOff, slot, root);
}

bool projectFileAvailable() { return projectReadsOk(); }

bool alertAvailable() { return sym::trusted() && sym::get("Alert::dialog") != 0; }

// Alert::IDialog::show's request and result (what Alert::ask builds on its stack, 16.0.5): kind 0 = question; the buttons
// that are empty are left out; notAgain adds the "do not ask again" box; context is an optional COM-style object.
struct AlertRequest {
    int32_t      kind = 0;
    std::wstring text;
    std::wstring button[3];
    bool         notAgain = false;
    void*        context = nullptr;
};
static_assert(offsetof(AlertRequest, text) == 0x08 && offsetof(AlertRequest, button) == 0x28 &&
              offsetof(AlertRequest, notAgain) == 0x88 && offsetof(AlertRequest, context) == 0x90 &&
              sizeof(AlertRequest) == 0x98, "Alert request layout");
struct AlertResult {
    int32_t code = -1;          // 1..3 = that button, 0 = closed without a button, -1 = not shown
    void*   object = nullptr;   // released through its vslot 2, as Alert::ask does
    uint8_t notAgain = 0;
    uint8_t pad[7]{};
};

int alertChoose(const wchar_t* text, const wchar_t* first, const wchar_t* second, const wchar_t* third)
{
    using GetFn = void* (__fastcall*)(char);
    using ShowFn = void* (__fastcall*)(void* self, AlertResult* out, const AlertRequest* in);
    auto get = (GetFn)(sym::trusted() ? sym::get("Alert::dialog") : 0);
    if (!get || !text || !first || !second || !*text) return -1;
    void* svc = get(0);
    if (!svc) return -1;
    AlertRequest req;
    req.text = text;
    req.button[0] = first;
    req.button[1] = second;
    if (third && *third) req.button[2] = third;
    AlertResult res;
    (*reinterpret_cast<ShowFn**>(svc))[0](svc, &res, &req);
    if (res.object) {
        using ReleaseFn = uint32_t (__fastcall*)(void*);
        (*reinterpret_cast<ReleaseFn**>(res.object))[2](res.object);
    }
    return res.code == 1 || res.code == 2 || (res.code == 3 && req.button[2].size()) ? res.code : res.code == 0 ? 0 : -1;
}

void* trackDeviceNode(void* track)
{
    // A plain read, no virtual call: the stored MTrack has no dependent and may be gone, and a stale read can then
    // only answer wrongly, never run code. Slot 28 (getDeviceNode) is 0x1c80010 = `mov rax,[rcx+0xC8]; ret` in the
    // vtables of MTrack, MAudioTrack, MAutomationTrack, MInstrumentTrack, MMidiTrack and Video::MVideoTrack.
    static int off = 0;             // asked for every track of a list
    if (off <= 0) off = O("MTrack.deviceNode");
    void* dev = nullptr;
    if (!track || off <= 0 || !hooks::safeCopy((const char*)track + off, &dev, sizeof dev)) return nullptr;
    return dev;
}

// The track a selected row belongs to: the row's own, or for an open lane the one it lies under. Cubase asks the same way
// (MAutomationTrackEvent's isSelected).
static void* trackOfRow(void* event)
{
    auto fromList = sym::fn<void*(__fastcall*)(void*, int32_t)>("MTrackEvent::fromList");
    for (int depth = 0; event && depth < 4 && tracks::isLane(className(event)); ++depth) {
        void* list = vcall<void*>(event, O("MEvent.vslot.getParent"));
        event = list && fromList ? fromList(list, 0) : nullptr;
    }
    return event;
}

void* selectedChannel(void** trackEvent, void** trackOut)
{
    if (trackEvent) *trackEvent = nullptr;
    if (trackOut) *trackOut = nullptr;
    void* root = activeRoot();
    if (!root) return nullptr;
    void* trackList = at(root, O("MRoot.trackList"));
    if (!trackList) return nullptr;
    auto collect = sym::fn<void(__fastcall*)(void*, std::vector<void*>*)>("Tracks::collectSelected");
    if (!collect) return nullptr;
    std::vector<void*> tracks;      // same MSVC STL + same ucrt heap as Cubase (/MD release)
    collect(trackList, &tracks);
    for (void* row : tracks) {
        void* t = trackOfRow(row);
        void* trk = (t && guard(t, "MTrackEvent")) ? at(t, O("MTrackEvent.track")) : nullptr;
        if (!trk) continue;
        void* dev = vcall<void*>(trk, O("Track.vslot.getDeviceNode"));
        if (dev && isTypeOf(dev, "VSTChannel")) {
            if (trackEvent) *trackEvent = t;
            if (trackOut) *trackOut = trk;
            return dev;
        }
    }
    return nullptr;
}

// What MTrackEvent vslot 55 (getName) returns, read without calling it (that call converts
// the FString to UTF-16 in place): Group / FX / VCA tracks (MDeviceTrackEvent) take the
// channel's "deviceName" value, every other track its list node's name. The channel's own
// FNode name is only the creation default ("GroupChannel", "Audio 01").
std::string trackDisplayName(void* t, void* ch)
{
    if (t && guard(t, "MTrackEvent")) {
        if (isTypeOf(t, "MDeviceTrackEvent")) {
            if (ch && guard(ch, "VSTChannel")) {
                std::string n = fstringText((char*)ch + O("PDeviceNode.deviceName") + O("StringValue.string"));
                if (!n.empty()) return n;
            }
        } else if (void* ln = at(t, O("MTrackEvent.listNode")); ln && guard(ln, "MDataNode")) {
            std::string n = fstringText((char*)ln + O("MDataNode.name"));
            if (!n.empty()) return n;
        }
    }
    return nodeName(ch);
}

std::vector<void*> insertSlots(void* ch)
{
    std::vector<void*> out;
    if (!ch) return out;
    if (!guard(ch, "VSTChannel")) return out;
    void* folder = at(ch, O("VSTChannel.inserts"));
    if (!folder || !guard(folder, "ASlotFolder")) return out;
    int n = nodeChildCount(folder);
    for (int i = 0; i < n && i < 64; ++i)
        if (void* s = nodeChild(folder, i); s && guard(s, "APluginSlot")) out.push_back(s);
    return out;
}

// ---------------------------------------------------------------- every track (Track List walk)
namespace {
// Tracks::collectSelected (16.0.5.174, 0x2E1EB20) up to the iterator's delete. It walks the track list collection
// (MRoot + 0x90): CmLinkedList at +0x18, vslot 39 makes a CmLinkedListIterator (vslot 1 done, 2 next, 0 deleting
// destructor); each node is a PTrackList whose CmArray at +0x10 has count (vslot 26) and at (vslot 33); an entry holds
// its MTrackEvent at +0x50, filtered by vslot 40 (isSelected). listedTracks() takes the same steps; it runs only while
// these bytes are there (offsets 0xDF..0xE2: the rel32 of the vector's grow call, not compared).
const uint8_t kCollectSelected[] = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x56, 0x57, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83,
    0xEC, 0x30, 0x48, 0x8B, 0xFA, 0x48, 0x8B, 0x02, 0x48, 0x3B, 0x42, 0x08, 0x74, 0x04, 0x48, 0x89, 0x42, 0x08, 0x48, 0x83,
    0xC1, 0x18, 0x48, 0x8B, 0x01, 0xFF, 0x90, 0x38, 0x01, 0x00, 0x00, 0x4C, 0x8B, 0xF8, 0x48, 0x89, 0x44, 0x24, 0x20, 0x48,
    0x85, 0xC0, 0x0F, 0x84, 0xBD, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x10, 0x48, 0x8B, 0xC8, 0xFF, 0x52, 0x08, 0x84, 0xC0, 0x0F,
    0x85, 0xAC, 0x00, 0x00, 0x00, 0x45, 0x33, 0xE4, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x49, 0x8B, 0x07, 0x49,
    0x8B, 0xCF, 0xFF, 0x50, 0x10, 0x4C, 0x8D, 0x70, 0x10, 0x49, 0x8B, 0x06, 0x49, 0x8B, 0xCE, 0xFF, 0x90, 0xD0, 0x00, 0x00,
    0x00, 0x8B, 0xE8, 0x41, 0x8B, 0xF4, 0x85, 0xC0, 0x7E, 0x6E, 0x0F, 0x1F, 0x40, 0x00, 0x66, 0x66, 0x0F, 0x1F, 0x84, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x4D, 0x8B, 0x06, 0x8B, 0xD6, 0x49, 0x8B, 0xCE, 0x41, 0xFF, 0x90, 0x08, 0x01, 0x00, 0x00, 0x48,
    0x85, 0xC0, 0x74, 0x41, 0x48, 0x8B, 0x58, 0x50, 0x48, 0x89, 0x5C, 0x24, 0x60, 0x48, 0x85, 0xDB, 0x74, 0x38, 0x48, 0x8B,
    0x03, 0x48, 0x8B, 0xCB, 0xFF, 0x90, 0x40, 0x01, 0x00, 0x00, 0x84, 0xC0, 0x74, 0x28, 0x48, 0x8B, 0x57, 0x08, 0x48, 0x3B,
    0x57, 0x10, 0x74, 0x0A, 0x48, 0x89, 0x1A, 0x48, 0x83, 0x47, 0x08, 0x08, 0xEB, 0x14, 0x4C, 0x8D, 0x44, 0x24, 0x60, 0x48,
    0x8B, 0xCF, 0xE8, 0x00, 0x00, 0x00, 0x00, 0xEB, 0x05, 0x4C, 0x89, 0x64, 0x24, 0x60, 0xFF, 0xC6, 0x3B, 0xF5, 0x7C, 0xA0,
    0x49, 0x8B, 0x07, 0x49, 0x8B, 0xCF, 0xFF, 0x50, 0x08, 0x84, 0xC0, 0x0F, 0x84, 0x5F, 0xFF, 0xFF, 0xFF, 0x4D, 0x85, 0xFF,
    0x74, 0x0D, 0x49, 0x8B, 0x07, 0xBA, 0x01, 0x00, 0x00, 0x00, 0x49, 0x8B, 0xCF, 0xFF, 0x10,
};
constexpr size_t kCollectRel = 0xDF;          // rel32 of the grow call: 4 bytes not compared
constexpr int kCollectionList = 0x18;         // PTrackListCollection: its CmLinkedList
constexpr int kListIteratorSlot = 0x138 / 8;  // CmLinkedList: CmLinkedListIterator* newIterator()
constexpr int kIterDeleteSlot = 0;            // CmLinkedListIterator: deleting destructor (flag 1)
constexpr int kIterDoneSlot = 1;              //   bool done()
constexpr int kIterNextSlot = 2;              //   PTrackList* next()
constexpr int kTrackListArray = 0x10;         // PTrackList: its CmArray of entries
constexpr int kArrayCountSlot = 0xD0 / 8;     // CmArray: int32 count()
constexpr int kArrayAtSlot = 0x108 / 8;       // CmArray: entry at(int32)
constexpr int kEntryTrackEvent = 0x50;        // entry: MTrackEvent*
int g_walkVerified = -1;                      // -1 not checked, 0 no, 1 yes
const char* g_walkWhy = "";                   // listedTracks(): where the last failed walk stopped
bool g_walkNotBuilt = false;                  // ... because the project has no track list (yet / any more)

bool walkVerified()
{
    if (g_walkVerified >= 0) return g_walkVerified == 1;
    g_walkVerified = 0;
    uintptr_t fn = sym::trusted() ? sym::get("Tracks::collectSelected") : 0;
    uint8_t code[sizeof kCollectSelected];
    if (!fn || !hooks::safeCopy((const void*)fn, code, sizeof code)) {
        CU_LOGW("tracks: Tracks::collectSelected not resolved: no track list this session");
        return false;
    }
    for (size_t i = 0; i < sizeof code; ++i) {
        if (i >= kCollectRel && i < kCollectRel + 4) continue;
        if (code[i] != kCollectSelected[i]) {
            CU_LOGW("tracks: Tracks::collectSelected differs from the verified code at +0x%zx: no track list this session", i);
            return false;
        }
    }
    if (O("MTrackEvent.vslot.isSelected") != 0x140 / 8 || O("MTrackEvent.track") <= 0) {
        CU_LOGW("tracks: MTrackEvent offsets are not the ones collectSelected uses: no track list this session");
        return false;
    }
    g_walkVerified = 1;
    CU_LOGI("tracks: Track List walk verified against Tracks::collectSelected");
    return true;
}

bool slotIsCode(void* obj, int slot)
{
    uintptr_t vp = 0, fn = 0;
    return obj && hooks::safeCopy(obj, &vp, sizeof vp) && vp &&
           hooks::safeCopy((const void*)(vp + 8 * (size_t)slot), &fn, sizeof fn) && hooks::isCodeAddr(fn);
}

// A guarded virtual call: false when the slot is no code or the call faulted.
template <class R, class... A>
bool sehVcall(R& out, void* obj, int slot, A... a)
{
    if (!slotIsCode(obj, slot)) return false;
    __try { out = vcall<R>(obj, slot, a...); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehDeleteIterator(void* it)
{
    if (!slotIsCode(it, kIterDeleteSlot)) return false;
    __try { vcall<void>(it, kIterDeleteSlot, (int32_t)1); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool isClass(void* o, const char* cls) { return o && className(o) == cls; }

// An MTrackEvent by its RTTI first (no call), then by its own isTypeOf (cached per vtable).
bool isTrackEvent(void* o) { return o && !className(o).empty() && isTypeOfCached(o, "MTrackEvent"); }

void logWalkStepOnce(const char* what, void* o)
{
    static std::set<std::string> logged;
    std::string key = std::string(what) + "|" + className(o);
    if (logged.insert(key).second)
        CU_LOGW("tracks: %s %p is %s, not walked", what, o, className(o).empty() ? "unknown" : className(o).c_str());
}
} // namespace

std::string className(void* o)
{
    uintptr_t vp = 0;
    if (!o || !hooks::safeCopy(o, &vp, sizeof vp) || !vp) return {};
    static std::map<uintptr_t, std::string> cache;
    if (auto it = cache.find(vp); it != cache.end()) return it->second;
    std::string r = hooks::rttiNameOf(o);
    if (r.rfind(".?AV", 0) == 0) {
        r = r.substr(4);
        if (size_t a = r.find('@'); a != std::string::npos) r.resize(a);
    } else {
        r.clear();
    }
    cache.emplace(vp, r);
    return r;
}

bool trackWalkAvailable() { return walkVerified(); }

const char* listedTracksWhy() { return g_walkWhy; }
bool listedTracksNotBuilt() { return g_walkNotBuilt; }

bool listedTracks(std::vector<ListedTrack>& out)
{
    out.clear();
    g_walkWhy = "";
    g_walkNotBuilt = false;
    if (!walkVerified()) { g_walkWhy = "walk not verified on this build"; return false; }
    void* root = activeRoot();
    if (!root) return true;   // no project: no tracks
    static kept::List<ListedTrack> last;
    if (last.get(root, out)) return true;
    void* coll = nullptr;
    if (!hooks::safeCopy((char*)root + O("MRoot.trackList"), &coll, sizeof coll)) { g_walkWhy = "MRoot.trackList unreadable"; return false; }
    // Null while a project opens (its root is there before its track list is built; seen on every start of Cubase 16.0.10
    // with a project) and when it closes (the list is gone before the root): not a failed walk, there is no list to read.
    if (!coll) { g_walkWhy = "MRoot.trackList is null"; g_walkNotBuilt = true; return false; }
    if (!isClass(coll, "PTrackListCollection")) { logWalkStepOnce("track list collection", coll); g_walkWhy = "collection is not a PTrackListCollection"; return false; }
    void* list = (char*)coll + kCollectionList;
    if (!isClass(list, "CmLinkedList")) { logWalkStepOnce("track list", list); g_walkWhy = "list is not a CmLinkedList"; return false; }
    void* it = nullptr;
    if (!sehVcall(it, list, kListIteratorSlot) || !it) { g_walkWhy = "newIterator failed"; return false; }
    if (!isClass(it, "CmLinkedListIterator")) { logWalkStepOnce("track list iterator", it); g_walkWhy = "iterator is not a CmLinkedListIterator"; return false; }   // left allocated: nothing of an unknown class is called
    int trackOff = O("MTrackEvent.track");
    bool ok = true;
    int lists = 0;            // the first has what is not divided off, the second one is above it in the window
    for (int nodes = 0; ok && nodes < 100000; ++nodes) {
        bool done = true;
        if (!sehVcall(done, it, kIterDoneSlot)) { g_walkWhy = "iterator done() failed"; ok = false; break; }
        if (done) break;
        void* node = nullptr;
        if (!sehVcall(node, it, kIterNextSlot) || !node) { g_walkWhy = "iterator next() failed"; ok = false; break; }
        if (!isClass(node, "PTrackList")) { logWalkStepOnce("track list node", node); continue; }
        ++lists;
        void* arr = (char*)node + kTrackListArray;
        if (!isClass(arr, "CmArray")) { logWalkStepOnce("track list array", arr); continue; }
        int32_t n = 0;
        if (!sehVcall(n, arr, kArrayCountSlot)) { g_walkWhy = "array count() failed"; ok = false; break; }
        for (int32_t i = 0; i < n && i < 100000; ++i) {
            void* entry = nullptr;
            if (!sehVcall(entry, arr, kArrayAtSlot, i)) { g_walkWhy = "array at() failed"; ok = false; break; }
            void* tev = nullptr;
            if (!entry || !hooks::safeCopy((char*)entry + kEntryTrackEvent, &tev, sizeof tev) || !tev) continue;
            if (!isTrackEvent(tev)) { logWalkStepOnce("track list entry's event", tev); continue; }
            if (tracks::isLane(className(tev))) {   // an open lane has a row of its own, under its track
                if (!out.empty() && trackSelected(tev) == 1) out.back().laneSelected = true;
                continue;
            }
            ListedTrack t;
            t.trackEvent = tev;
            hooks::safeCopy(tev, &t.vtable, sizeof t.vtable);
            hooks::safeCopy((char*)tev + trackOff, &t.track, sizeof t.track);
            t.upper = lists > 1;
            out.push_back(t);
        }
    }
    if (!sehDeleteIterator(it)) { g_walkWhy = "iterator delete failed"; ok = false; }
    if (ok) last.put(root, out);
    return ok;
}

int trackSelected(void* tev)
{
    if (!walkVerified() || !isTrackEvent(tev)) return -1;
    bool sel = false;
    return sehVcall(sel, tev, O("MTrackEvent.vslot.isSelected")) ? (sel ? 1 : 0) : -1;
}

bool trackColor(void* tev, uint32_t* argb)
{
    if (argb) *argb = 0;
    int ctlOff = O("MTrackEvent.colorController"), lookup = O("IController.vslot.lookupValue");
    if (!tev || ctlOff <= 0 || lookup <= 0 || !isTrackEvent(tev)) return false;
    void* ctl = nullptr;
    if (!hooks::safeCopy((char*)tev + ctlOff, &ctl, sizeof ctl) || !ctl) return false;
    if (!isClass(ctl, "MTrackEventColorController")) { logWalkStepOnce("track colour controller", ctl); return false; }
    void* v = nullptr;
    if (!sehVcall(v, ctl, lookup, "colorspec") || !v) return false;
    if (!isClass(v, "UColorValue")) { logWalkStepOnce("track colour value", v); return false; }
    if (argb) *argb = (uint32_t)valueGetInt(v);
    return true;
}

namespace {
void* sehSlotDevice(void* s, int slot)
{
    __try { return vcall<void*>(s, slot); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
} // namespace

void* slotDevice(void* s)
{
    int slot = O("APluginSlot.vslot.getDevice");
    return (s && slot > 0 && guard(s, "APluginSlot")) ? sehSlotDevice(s, slot) : nullptr;
}
int   slotIndex(void* s)  { return s ? at<int32_t>(s, O("APluginSlot.index")) : -1; }
// Active and bypass go through the slot's own Binding::Values ("on" / "bypass"),
// the same objects the Inspector and MixConsole buttons are bound to
// (active-value="on", bypass-value="bypass"), so every view and the history stay
// in sync. (vslot 126/127 are setDeactivated/isDeactivated on flag 0x40 and skip
// the value layer, which left the Inspector button out of step.)
static void* slotValue(void* s, const char* name) { int off = O(name); return (s && off > 0) ? (char*)s + off : nullptr; }
bool  slotActive(void* s)
{
    if (void* v = slotValue(s, "APluginSlot.value.on")) return valueGetInt(v) != 0;
    return s && !vcall<bool>(s, O("APluginSlot.vslot.isDeactivated"));
}
void  slotSetActive(void* s, bool on)
{
    if (void* v = slotValue(s, "APluginSlot.value.on")) valueSetInt(v, on ? 1 : 0);
}
bool  slotBypassed(void* s)
{
    if (void* v = slotValue(s, "APluginSlot.value.bypass")) return valueGetInt(v) != 0;
    return false;
}
void  slotSetBypassed(void* s, bool on)
{
    if (void* v = slotValue(s, "APluginSlot.value.bypass")) valueSetInt(v, on ? 1 : 0);
}

void* effectEditController(void* e)
{
    if (!e || !isTypeOf(e, "VstCtrlInternalEffect")) return nullptr;
    void* host = at(e, O("Effect.editControllerHost"));
    return host ? at(host, O("VstEditController.controller")) : nullptr;
}

bool isVst2Controller(void* ec)
{
    if (!ec) return false;
    HMODULE vstpm = GetModuleHandleW(L"VSTPlugManager.dll");
    if (!vstpm) return false;
    void* vt = nullptr;
    if (!hooks::safeCopy(ec, &vt, sizeof vt) || !vt) return false;
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(vt), &mod))
        return false;
    return mod == vstpm;
}

void* effectComponentHandler(void* e)
{
    return (e && isTypeOf(e, "VstCtrlInternalEffect")) ? (char*)e + O("Effect.componentHandler") : nullptr;
}

// Not the handler's beginEdit / endEdit, which are the plug-in's side: endEdit (0x2069420) takes the value from the
// controller once more, and a plug-in that applies setParamNormalized later (HALion, Groove Agent) still answers the old
// one there, which Cubase then keeps and sends to the processor in place of the new one.
bool effectParamEdit(void* e, uint32_t paramId, bool on)
{
    if (!e || !isTypeOf(e, "VstCtrlInternalEffect")) return false;
    const int32_t tag = static_cast<int32_t>(paramId + static_cast<uint32_t>(O("VstParam.tagBase")));
    void* v = vcall<void*>(e, O("PDeviceNode.vslot.getValueByTag"), tag);
    if (!v || at<int32_t>(v, O("BindingValue.tag")) != tag || !isTypeOfCached(v, "VstParamValue")) return false;
    vcall<void>((char*)v + O("BindingValue.ivalue"), O("IValue.vslot.edit"), static_cast<uint8_t>(on ? 1 : 0));
    return true;
}


void effectOpenEditor(void* e)
{
    if (!e) return;
    // What IOpenPluginEditor does internally, valid for every device type
    // (VstCtrlExternalEffect has no IOpenPluginEditor subobject at +0x4C8).
    void* v = vcall<void*>(e, O("PDeviceNode.vslot.getValueByTag"), (int32_t)O("Effect.tag.edit"));
    if (v && valueGetInt(v) == 0) valueSetInt(v, 1);
}

namespace {
using FindWindowFn = void* (__fastcall*)(void*, void*);
using CloseEditorFn = bool (__fastcall*)(void*);

void* sehFindWindow(FindWindowFn find, void* desk, void* arg)
{
    __try { return find(desk, arg); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return (void*)-1; }
}

using FindModelWindowFn = void* (__fastcall*)(void*, const char*, void*);

void* sehFindModelWindow(FindModelWindowFn find, void* desk, const char* cls, void* model)
{
    __try { return find(desk, cls, model); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return (void*)-1; }
}

constexpr Guid kIWin32WindowIid(0xC406BE43, 0xADB9, 0xC843, 0x90, 0xBA, 0x16, 0x14, 0xD9, 0xB9, 0x2B, 0x62);

HWND sehPlatformHwnd(void* platformWindow, int slot)
{
    __try {
        void* w32 = nullptr;
        if (static_cast<Steinberg::FUnknown*>(platformWindow)->queryInterface(kIWin32WindowIid.t, &w32) != Steinberg::kResultOk || !w32)
            return nullptr;
        HWND h = vcall<HWND>(w32, slot);
        static_cast<Steinberg::FUnknown*>(w32)->release();
        return h;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

int sehCloseEditor(CloseEditorFn fn, void* effect)
{
    __try { return fn(effect) ? 1 : 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

using RemoveDepFn = void (__fastcall*)(void*, void*);

bool sehAddDep(void* obj, int slot, void* dep)
{
    uintptr_t vp = 0, fn = 0;
    if (!hooks::safeCopy(obj, &vp, sizeof vp) || !vp) return false;
    if (!hooks::safeCopy((const void*)(vp + 8 * (size_t)slot), &fn, sizeof fn) || !hooks::isCodeAddr(fn)) return false;
    __try { vcall<void>(obj, slot, dep); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// The UpdateHandler's FLock (a CRITICAL_SECTION at gUpdateHandler + 0x18), or nullptr. Every call into the handler
// below is guarded by faultFilter(): a fault inside the lock must not be swallowed (it would leave the lock held and
// the next call from any thread hang for good instead of crashing where the fault is).
CRITICAL_SECTION* handlerLock()
{
    auto g = reinterpret_cast<const void*>(sym::get("gUpdateHandler"));
    int off = O("UpdateHandler.lockCs");
    void* gh = nullptr;
    if (!g || off <= 0 || !hooks::safeCopy(g, &gh, sizeof gh) || !gh) return nullptr;
    return reinterpret_cast<CRITICAL_SECTION*>((char*)gh + off);
}

std::atomic<CRITICAL_SECTION*> g_handlerCs{ nullptr };   // set once the probe passed: read in exception filters, which must not allocate

LONG lockDepth(const CRITICAL_SECTION* cs)
{
    return cs && cs->OwningThread == reinterpret_cast<HANDLE>((ULONG_PTR)GetCurrentThreadId()) ? cs->RecursionCount : 0;
}

// SEH filter for the calls into the handler: a fault before Cubase took the lock is swallowed, a fault while this
// thread holds it (depth above the entry depth) is not: the handler's tables may be half edited, nothing in the locked
// regions calls into objects, so the process should die with a dump at the real site rather than go on or hang.
LONG faultFilter(const CRITICAL_SECTION* cs, LONG keep)
{
    return lockDepth(cs) > keep ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER;
}

bool sehCallRemoveDep(RemoveDepFn fn, void* fobj, void* dep)
{
    CRITICAL_SECTION* cs = handlerLock();
    LONG keep = lockDepth(cs);
    __try { fn(fobj, dep); return true; }
    __except (faultFilter(cs, keep)) { return false; }
}

bool sehChanged(void* obj, int slot, int32_t msg)
{
    __try { vcall<void>(obj, slot, msg); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Counts update() calls; static, so a dependent that stays registered after a failed probe never dangles.
class ProbeDep final : public Steinberg::IDependent {
public:
    int calls = 0;
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID iid, void** obj) override
    {
        if (iidEq(iid, Steinberg::FUnknown_iid) || iidEq(iid, Steinberg::IDependent_iid)) {
            *obj = static_cast<Steinberg::IDependent*>(this); return Steinberg::kResultOk;
        }
        *obj = nullptr; return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return 1; }
    Steinberg::uint32 PLUGIN_API release() override { return 1; }
    void PLUGIN_API update(Steinberg::FUnknown*, Steinberg::int32) override { ++calls; }
};

// Part of what removeDependentSafe() relies on, tried on a throwaway FObject: removing a dependent with a null object
// detaches exactly that dependent (no fault, no call afterwards) and leaves the others registered and called.
bool probeDetach()
{
    int addSlot = O("FObject.vslot.addDependent"), changedSlot = O("FObject.vslot.changed");
    if (addSlot <= 0 || changedSlot <= 0) return false;
    void* obj = controllerCreate(ControllerHooks{});
    if (!obj) return false;
    static ProbeDep kept, detached;
    kept.calls = detached.calls = 0;
    bool ok = sehAddDep(obj, addSlot, &kept) && sehAddDep(obj, addSlot, &detached) &&
              sehCallRemoveDep(reinterpret_cast<RemoveDepFn>(g_fobjRemoveDepFn), nullptr, &detached) &&
              sehChanged(obj, changedSlot, Steinberg::IDependent::kChanged) &&
              kept.calls == 1 && detached.calls == 0;
    removeDependent(obj, &kept);          // never leave a registration behind, whatever the result
    removeDependent(obj, &detached);
    controllerRelease(obj);
    return ok;
}

bool readPtr(const void* addr, void** out)
{
    if (!hooks::safeCopy(addr, out, sizeof(void*))) { *out = nullptr; return false; }
    return true;
}

using CancelUpdatesFn = uint32_t (__fastcall*)(void* manager, void* fobject);

bool sehCancel(CancelUpdatesFn fn, void* manager, void* fobject, uint32_t& rc)
{
    CRITICAL_SECTION* cs = handlerLock();
    LONG keep = lockDepth(cs);
    __try { rc = fn(manager, fobject); return true; }
    __except (faultFilter(cs, keep)) { return false; }
}

// The live IUpdateManager (gUpdateHandler + 8) and the verified cancelUpdates, or nullptr: the manager's vtable slot 3
// must be that very function. Read afresh on every call, Cubase clears the global when the handler dies.
void* updateManager(CancelUpdatesFn& fn)
{
    fn = sym::fn<CancelUpdatesFn>("IUpdateManager::cancelUpdates");
    auto gh = reinterpret_cast<const void*>(sym::get("gUpdateHandler"));
    int sub = O("UpdateHandler.managerSubobj"), slot = O("UpdateManager.vslot.cancelUpdates");
    void* handler = nullptr;
    if (!fn || !gh || sub <= 0 || slot < 0 || !readPtr(gh, &handler) || !handler) return nullptr;
    void* mgr = (char*)handler + sub;
    uintptr_t vp = 0, f = 0;
    if (!hooks::safeCopy(mgr, &vp, sizeof vp) || !vp) return nullptr;
    if (!hooks::safeCopy((const void*)(vp + 8 * (size_t)slot), &f, sizeof f) || f != (uintptr_t)fn) return nullptr;
    return mgr;
}

// Entries in the deferred-update deque (read without Cubase's lock: a count, not a handle on anything).
bool deferredCount(void* mgr, uint64_t& n)
{
    int qOff = O("UpdateManager.queue"), cOff = O("UpdateQueue.deferredCount");
    void* q = nullptr;
    return qOff > 0 && cOff > 0 && readPtr((char*)mgr + qOff, &q) && q && hooks::safeCopy((char*)q + cOff, &n, sizeof n);
}

// cancelUpdates(fobject) on `mgr`: the entries it removed (the deque's size before minus after), -1 when it did not run.
int cancelOn(void* mgr, CancelUpdatesFn fn, void* fobject)
{
    uint64_t before = 0, after = 0;
    bool counted = deferredCount(mgr, before);
    if (counted && before == 0) return 0;     // nothing queued: no lock, nothing to race with a flush on another thread
    uint32_t rc = 1;
    if (!sehCancel(fn, mgr, fobject, rc) || rc != 0) return -1;
    if (!counted || !deferredCount(mgr, after) || after > before) return 0;
    return (int)(before - after);
}

// What cancelDeferredUpdates() relies on, tried on a throwaway FObject: the manager is found, a dependent makes
// deferUpdate() queue one entry for the object, and cancelUpdates removes that entry and no other. The counts are read
// without Cubase's lock, so a try can be spoiled by another thread queueing or flushing meanwhile: it is repeated.
bool probeCancelOnce(void* mgr, CancelUpdatesFn fn)
{
    int addSlot = O("FObject.vslot.addDependent"), deferSlot = O("FObject.vslot.deferUpdate");
    if (addSlot <= 0 || deferSlot <= 0) return false;
    void* obj = controllerCreate(ControllerHooks{});
    if (!obj) return false;
    static ProbeDep dep;
    dep.calls = 0;
    bool ok = false;
    uint64_t base = 0, queued = 0, left = 0;
    if (deferredCount(mgr, base) && sehAddDep(obj, addSlot, &dep) &&
        sehChanged(obj, deferSlot, 0x3F8) &&                          // same call shape as changed(msg)
        deferredCount(mgr, queued) && queued == base + 1) {
        int removed = cancelOn(mgr, fn, obj);
        ok = removed == 1 && deferredCount(mgr, left) && left == base && dep.calls == 0;
    }
    removeDependent(obj, &dep);           // never leave a registration behind, whatever the result
    controllerRelease(obj);
    return ok;
}

bool probeCancel()
{
    CancelUpdatesFn fn = nullptr;
    void* mgr = updateManager(fn);
    CRITICAL_SECTION* cs = handlerLock();
    if (!mgr || !cs) {
        CU_LOGW("dependents: cancelUpdates probe: update manager %p or its lock %p not found", mgr, (void*)cs);
        return false;
    }
    for (int attempt = 1; attempt <= 5; ++attempt) {
        // Another thread may hold the lock, or queue / flush, at any instant: only an idle lock is probed, and a
        // spoiled try is repeated.
        if (cs->LockCount == -1 && cs->RecursionCount == 0 && probeCancelOnce(mgr, fn)) return true;
        CU_LOGW("dependents: cancelUpdates probe: try %d of 5 did not pass (manager %p, lock count %ld)", attempt, mgr, (long)cs->LockCount);
        Sleep(3);
    }
    return false;
}

using TriggerUpdatesFn = int32_t (__fastcall*)(void* manager, void* fobject);

bool sehTrigger(TriggerUpdatesFn fn, void* manager, void* fobject, int32_t& rc)
{
    CRITICAL_SECTION* cs = handlerLock();
    LONG keep = lockDepth(cs);
    __try { rc = fn(manager, fobject); return true; }
    __except (faultFilter(cs, keep)) { return false; }
}

// The live IUpdateManager (gUpdateHandler + 8) and the verified triggerDeferredUpdates, or nullptr: the manager's vtable slot 4
// must be that very function.
void* triggerManager(TriggerUpdatesFn& fn)
{
    fn = sym::fn<TriggerUpdatesFn>("IUpdateManager::triggerDeferredUpdates");
    auto gh = reinterpret_cast<const void*>(sym::get("gUpdateHandler"));
    int sub = O("UpdateHandler.managerSubobj"), slot = O("UpdateManager.vslot.triggerDeferredUpdates");
    void* handler = nullptr;
    if (!fn || !gh || sub <= 0 || slot < 0 || !readPtr(gh, &handler) || !handler) return nullptr;
    void* mgr = (char*)handler + sub;
    uintptr_t vp = 0, f = 0;
    if (!hooks::safeCopy(mgr, &vp, sizeof vp) || !vp) return nullptr;
    if (!hooks::safeCopy((const void*)(vp + 8 * (size_t)slot), &f, sizeof f) || f != (uintptr_t)fn) return nullptr;
    return mgr;
}

// What flushDeferredUpdates() relies on, tried on a throwaway FObject: a dependent makes deferUpdate() queue one entry for the
// object, and triggerDeferredUpdates(object) dispatches exactly that entry to the dependent (once) and returns 0. The counts are
// read without Cubase's lock, so a try can be spoiled by another thread queueing or flushing meanwhile: it is repeated.
bool probeTriggerOnce(void* mgr, TriggerUpdatesFn fn)
{
    int addSlot = O("FObject.vslot.addDependent"), deferSlot = O("FObject.vslot.deferUpdate");
    if (addSlot <= 0 || deferSlot <= 0) return false;
    void* obj = controllerCreate(ControllerHooks{});
    if (!obj) return false;
    static ProbeDep dep;
    dep.calls = 0;
    bool ok = false;
    uint64_t base = 0, queued = 0, left = 0;
    int32_t rc = -1;
    if (deferredCount(mgr, base) && sehAddDep(obj, addSlot, &dep) &&
        sehChanged(obj, deferSlot, 0x3F8) &&                          // same call shape as changed(msg)
        deferredCount(mgr, queued) && queued == base + 1 && sehTrigger(fn, mgr, obj, rc))
        ok = rc == 0 && dep.calls == 1 && deferredCount(mgr, left) && left == base;
    removeDependent(obj, &dep);           // never leave a registration behind, whatever the result
    controllerRelease(obj);
    return ok;
}

bool probeTrigger(void* mgr, TriggerUpdatesFn fn)
{
    CRITICAL_SECTION* cs = handlerLock();
    if (!cs) {
        CU_LOGW("deferred updates: triggerDeferredUpdates probe: the update handler's lock %p was not found", (void*)cs);
        return false;
    }
    for (int attempt = 1; attempt <= 5; ++attempt) {
        // Same care as probeCancel: only an idle lock is probed, and a spoiled try is repeated.
        if (cs->LockCount == -1 && cs->RecursionCount == 0 && probeTriggerOnce(mgr, fn)) return true;
        CU_LOGW("deferred updates: triggerDeferredUpdates probe: try %d of 5 did not pass (manager %p, lock count %ld)", attempt, mgr,
                (long)cs->LockCount);
        Sleep(3);
    }
    return false;
}

bool sehReadStdString(const void* addr, char* out, size_t cap)
{
    if (!out || cap == 0) return false;
    out[0] = 0;
    __try {
        const auto* s = reinterpret_cast<const std::string*>(addr);
        size_t sz = s->size();
        if (sz > 512) return false;
        size_t n = sz < cap - 1 ? sz : cap - 1;
        memcpy(out, s->data(), n);
        out[n] = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
        return false;
    }
}

using SetSizeConstraintsFn = void (__fastcall*)(void*, const SizeConstraints*);
bool sehSetSizeConstraints(SetSizeConstraintsFn fn, void* uview, const SizeConstraints* sc)
{
    __try { fn(uview, sc); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehRelayout(void* container, int slot)
{
    __try { vcall<void>(container, slot); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

using LocalToScreenFn = int32_t* (__fastcall*)(void*, int32_t*);
using SetFrameFn = void (__fastcall*)(void*, const int32_t*, bool);

bool sehLocalToScreen(LocalToScreenFn fn, void* uview, int32_t pt[2])
{
    __try { fn(uview, pt); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehSetFrame(SetFrameFn fn, void* uview, const int32_t rect[4], bool update)
{
    __try { fn(uview, rect, update); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehValueToString(void* v, int slot, wchar_t out[128])
{
    out[0] = 0;
    __try {
        vcall<void>((char*)v + 0x10, slot, out);
        out[127] = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
        return false;
    }
}

// From verifyLayout's startup scan (lateStart runs it before any canvas exists; a caller before that runs the one
// scan itself). Callers check sym::trusted() first, as verifyLayout only runs on a trusted build.
uintptr_t win32PlugViewVtable()
{
    verifyLayout();
    return g_win32PlugViewVt;
}
} // namespace

void* windowHandle(void* uwindow)
{
    void* holder = nullptr;
    void* pw = nullptr;
    const int h = O("UWindow.platformHolder"), w = O("UWindow.platformWindow"), slot = O("IWin32Window.vslot.hwnd");
    if (!uwindow || !sym::trusted() || h <= 0 || w <= 0 || slot <= 0 ||
        !hooks::safeCopy((char*)uwindow + h, &holder, sizeof holder) || !holder ||
        !hooks::safeCopy((char*)holder + w, &pw, sizeof pw) || !pw) return nullptr;
    HWND hwnd = sehPlatformHwnd(pw, slot);
    return hwnd && IsWindow(hwnd) && GetWindowThreadProcessId(hwnd, nullptr) == GetCurrentThreadId() ? hwnd : nullptr;
}

bool activeProjectWindow(void*& hwnd)
{
    hwnd = nullptr;
    auto find = sym::fn<FindModelWindowFn>("UDesktop::findWindowByModel");
    auto desk = (void**)sym::get("gDesktop");
    void* root = sym::trusted() && projectReadsOk() ? activeRoot() : nullptr;
    const int docOff = O("MRoot.document");
    void* doc = nullptr;
    if (!find || !desk || !*desk || !root || docOff <= 0 || !hooks::safeCopy((char*)root + docOff, &doc, sizeof doc) || !doc ||
        !isTypeOfCached(doc, "PArrangement")) return false;
    void* w = sehFindModelWindow(find, *desk, "UWindow", doc);
    if (w == (void*)-1) { CU_LOGW("project window: Cubase's window lookup faulted"); return false; }
    HWND inner = static_cast<HWND>(windowHandle(w));
    hwnd = inner ? GetAncestor(inner, GA_ROOT) : nullptr;
    return true;
}

bool effectHasEditorWindow(void* e)
{
    if (!e || !sym::trusted() || !guard(e, "VstCtrlEffect")) return false;
    auto find = sym::fn<FindWindowFn>("UDesktop::findWindowByController");
    auto desk = (void**)sym::get("gDesktop");
    int ctrlOff = O("Effect.controllerSubobj");
    if (!find || !desk || !*desk || ctrlOff <= 0) return false;
    void* w = sehFindWindow(find, *desk, (char*)e + ctrlOff);
    return w != nullptr && w != (void*)-1;
}

bool effectCloseEditor(void* e)
{
    if (!e) return false;
    if (sym::trusted() && guard(e, "VstCtrlEffect")) {
        if (auto closeFn = sym::fn<CloseEditorFn>("VstCtrlEffect::closeEditorWindow")) {
            int r = sehCloseEditor(closeFn, e);
            if (r >= 0) return r != 0;
            CU_LOGW("effectCloseEditor: closeEditorWindow faulted");
        }
    }
    // Fallback when closeEditorWindow is unavailable or device is not a VstCtrlEffect:
    // clear tag 0x1005; if the window was hidden (UWindow::hide), Cubase shows it and
    // flips 0x1005 back to 1, so a second clear closes it.
    void* v = vcall<void*>(e, O("PDeviceNode.vslot.getValueByTag"), (int32_t)O("Effect.tag.edit"));
    if (!v || valueGetInt(v) == 0) return false;
    valueSetInt(v, 0);
    if (valueGetInt(v) != 0) valueSetInt(v, 0);
    return true;
}

bool effectEditorShown(void* e)
{
    if (!e) return false;
    if (effectHasEditorWindow(e)) return true;
    void* v = vcall<void*>(e, O("PDeviceNode.vslot.getValueByTag"), (int32_t)O("Effect.tag.edit"));
    return v && valueGetInt(v) != 0;
}

void effectShowEditor(void* e, bool show)
{
    if (!e) return;
    if (!show) { effectCloseEditor(e); return; }
    effectOpenEditor(e);
}

bool addDependent(void* fobject, void* idependent)
{
    if (!fobject || !idependent || !sym::trusted()) return false;
    int slot = O("FObject.vslot.addDependent");
    return slot > 0 && sehAddDep(fobject, slot, idependent);
}

bool removeDependent(void* fobject, void* idependent)
{
    if (!fobject || !idependent || !sym::trusted()) return false;
    int slot = O("FObject.vslot.removeDependent");
    return slot > 0 && sehAddDep(fobject, slot, idependent);
}

bool dependentsDetachable()
{
    if (!sym::trusted() || !verifyLayout() || !g_fobjRemoveDepFn) return false;
    if (g_detachProbe < 0) {
        bool detach = probeDetach();
        if (detach) CU_LOGI("dependents: detach by removeDependent(nullptr, dep) verified");
        else CU_LOGW("dependents: removeDependent(nullptr, dep) did not detach on the live handler: listeners cannot be detached safely, "
                     "so embedding, the top-bar API and the model's lifetime listeners stay off for this session");
        // A detached dependent leaves the deferred updates Cubase queued for its object: they must be cancellable too.
        bool cancel = detach && probeCancel();
        if (cancel) {
            g_handlerCs.store(handlerLock(), std::memory_order_release);
            g_cancelOk.store(true, std::memory_order_release);
            CU_LOGI("dependents: IUpdateManager::cancelUpdates verified (removed the one entry queued for the probe object)");
        } else if (detach) {
            CU_LOGW("dependents: IUpdateManager::cancelUpdates did not work on the live handler: listeners leave deferred updates "
                    "behind, so embedding, the top-bar API and the model's lifetime listeners stay off for this session");
        }
        g_detachProbe = cancel ? 1 : 0;
    }
    return g_detachProbe == 1;
}

bool removeDependentAlive(void* fobject, void* idependent)
{
    if (!idependent || !dependentsDetachable()) return false;
    // Cubase's own removeDependent(obj, dep): zeroes the dependent in a dispatch in flight and, when it was the last
    // dependent of the object, cancels the deferred updates queued for it. Only for an object that is alive (it is
    // queried for its FObject interface): a plausible vtable is checked first, a fault is swallowed.
    uintptr_t vp = 0, fn = 0;
    if (fobject && hooks::safeCopy(fobject, &vp, sizeof vp) && vp && hooks::safeCopy((const void*)vp, &fn, sizeof fn) &&
        hooks::isCodeAddr(fn))
        sehCallRemoveDep(reinterpret_cast<RemoveDepFn>(g_fobjRemoveDepFn), fobject, idependent);
    // The null form removes the dependent wherever it is registered, so it is gone even if the call above was skipped,
    // faulted or `fobject` was not the object it watched.
    return removeDependentSafe(idependent);
}

long faultFilterOuter()
{
    // Evaluated at the fault, before any unwinding: this thread holding the UpdateHandler's lock means the fault is
    // inside the handler (we never take that lock ourselves, and Cubase releases it before it calls a dependent).
    // Reads one cached pointer and two fields, no allocation, nothing that can fault again.
    const CRITICAL_SECTION* cs = g_handlerCs.load(std::memory_order_acquire);
    return lockDepth(cs) > 0 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER;
}

// ---------------------------------------------------------------- unstable mode
namespace {
using CrashReportFn = int64_t(__fastcall*)(void* any, EXCEPTION_POINTERS* ep);   // `any`: not read (Context slot 12)
using UnstableGetFn = uint8_t(__fastcall*)();
using UnstableSetFn = void(__fastcall*)();
CrashReportFn g_crashReportFn = nullptr;
UnstableGetFn g_isUnstableFn = nullptr;
UnstableSetFn g_setUnstableFn = nullptr;

// The flag byte both leaf functions use: setUnstable is `mov byte [rip+d], 1; ret`, isUnstable `movzx eax, byte
// [rip+d]; ret` (both 7-byte instructions, disp32 after the opcode). Anything else (another build where the signature
// still hits) and the pair is not used.
uintptr_t flagOf(uintptr_t fn, const uint8_t* op, size_t opLen, const uint8_t* tail, size_t tailLen)
{
    uint8_t b[16]{};
    if (!fn || opLen + 4 + tailLen > sizeof b || !hooks::safeCopy((const void*)fn, b, opLen + 4 + tailLen)) return 0;
    if (memcmp(b, op, opLen) || memcmp(b + opLen + 4, tail, tailLen)) return 0;
    int32_t d = 0;
    memcpy(&d, b + opLen, 4);
    return fn + 7 + d;
}

} // namespace

void unstableStart()
{
    const auto& img = hooks::host();
    auto get = sym::get("CrashHandler::isUnstable"), set = sym::get("CrashHandler::setUnstable");
    static const uint8_t getOp[] = { 0x0F, 0xB6, 0x05 }, getTail[] = { 0xC3 };
    static const uint8_t setOp[] = { 0xC6, 0x05 }, setTail[] = { 0x01, 0xC3 };
    uintptr_t fGet = flagOf(get, getOp, sizeof getOp, getTail, sizeof getTail);
    uintptr_t fSet = flagOf(set, setOp, sizeof setOp, setTail, sizeof setTail);
    if (fGet && fGet == fSet) {
        g_isUnstableFn = reinterpret_cast<UnstableGetFn>(get);
        g_setUnstableFn = reinterpret_cast<UnstableSetFn>(set);
    }
    if (uintptr_t r = sym::get("CrashHandler::report"); r && hooks::isCodeAddr(r)) g_crashReportFn = reinterpret_cast<CrashReportFn>(r);
    if (!g_isUnstableFn)
        CU_LOGE("unstable mode: %s - a fault in a mod with hooks or patches is passed on as before (Cubase crashes or "
                "shows its own dialog)", !get || !set ? "CrashHandler::isUnstable / setUnstable unresolved"
                                                      : "CrashHandler::isUnstable / setUnstable do not match");
    else if (!g_crashReportFn)
        CU_LOGW("unstable mode: CrashHandler::report unresolved - a fault in a mod with hooks or patches sets the flag "
                "without Cubase's dialog (flag rva %llx)", (unsigned long long)(fGet - img.base));
    else
        CU_LOGI("unstable mode: ready (report rva %llx, flag rva %llx)", (unsigned long long)((uintptr_t)g_crashReportFn - img.base),
                (unsigned long long)(fGet - img.base));
}

bool unstableAvailable() { return g_isUnstableFn && g_setUnstableFn; }
bool cubaseUnstable() { return g_isUnstableFn && g_isUnstableFn() != 0; }
void setCubaseUnstable() { if (g_setUnstableFn) g_setUnstableFn(); }
bool crashReportAvailable() { return g_crashReportFn != nullptr; }

bool crashReport(void* exceptionPointers)
{
    if (!g_crashReportFn || !exceptionPointers) return false;
    g_crashReportFn(nullptr, static_cast<EXCEPTION_POINTERS*>(exceptionPointers));
    return true;
}

int cancelDeferredUpdates(void* fobject)
{
    if (!fobject || !g_cancelOk.load(std::memory_order_acquire)) return -1;
    CancelUpdatesFn fn = nullptr;
    void* mgr = updateManager(fn);
    int n = mgr ? cancelOn(mgr, fn, fobject) : -1;
    if (n < 0) CU_LOGW("update manager: cancelUpdates for %p did not run", fobject);
    else CU_LOGD("update manager: %d deferred update(s) cancelled for %p", n, fobject);
    return n;
}

bool flushDeferredUpdates()
{
    static int s_probe = -1;              // UI thread only, like every caller
    if (!sym::trusted()) return false;
    TriggerUpdatesFn fn = nullptr;
    void* mgr = triggerManager(fn);
    if (!mgr) return false;
    if (s_probe < 0) {
        s_probe = probeTrigger(mgr, fn) ? 1 : 0;
        if (s_probe) CU_LOGI("deferred updates: IUpdateManager::triggerDeferredUpdates verified (dispatched the one entry queued for the probe object)");
        else CU_LOGW("deferred updates: IUpdateManager::triggerDeferredUpdates did not work on the live handler: queued view updates "
                     "are left to Cubase's own idle");
    }
    int32_t rc = -1;
    return s_probe == 1 && sehTrigger(fn, mgr, nullptr, rc) && rc == 0;
}

bool removeDependentSafe(void* idependent)
{
    if (!idependent || !dependentsDetachable()) return false;
    return sehCallRemoveDep(reinterpret_cast<RemoveDepFn>(g_fobjRemoveDepFn), nullptr, idependent);
}

bool readViewMetrics(void* uview, int32_t frame[4], SizeConstraints& sc)
{
    memset(frame, 0, sizeof(int32_t) * 4);
    sc = SizeConstraints{};
    if (!uview || !sym::trusted()) return false;
    void* node = nullptr;
    if (!readPtr((char*)uview + O("UView.node"), &node) || !node) return false;
    if (!hooks::safeCopy((char*)node + O("UINode.frame"), frame, sizeof(int32_t) * 4)) return false;
    if (!hooks::safeCopy((char*)node + O("UINode.sizeConstraints"), &sc, sizeof sc)) return false;
    return true;
}

static std::string viewId(void* uview)
{
    if (!uview) return {};
    void* node = nullptr;
    if (!readPtr((char*)uview + O("UView.node"), &node) || !node) return {};
    char buf[256]{};
    return sehReadStdString((char*)node + O("UINode.id"), buf, sizeof buf) ? std::string(buf) : std::string();
}

bool lowerZoneVtableReady()
{
    return sym::trusted() && win32PlugViewVtable() != 0;
}

void* findUPlugView(void* topCanvasIPlugView, void* topCanvasFrame)
{
    if (!topCanvasIPlugView || !topCanvasFrame || !sym::trusted()) return nullptr;
    uintptr_t wpvExpectedVt = win32PlugViewVtable();
    if (!wpvExpectedVt) return nullptr;

    // Looked up once (the map is fixed once trusted): zone views call this on their canvas timer.
    static const int frameSub = O("Win32PlugView.frameSubobj");
    static const int uplugOff = O("Win32PlugView.uplugFrame");
    static const int plugOff  = O("Win32PlugView.plugView");
    static const int upvSub   = O("UPlugView.frameSubobj");
    if (frameSub < 0 || uplugOff < 0 || plugOff < 0 || upvSub < 0) return nullptr;

    char* wpv = (char*)topCanvasFrame - frameSub;
    void* wpvVt = nullptr;
    void* wpvPlug = nullptr;
    void* iframe = nullptr;
    if (!readPtr(wpv, &wpvVt) || !readPtr(wpv + plugOff, &wpvPlug) || !readPtr(wpv + uplugOff, &iframe))
        return nullptr;
    if ((uintptr_t)wpvVt != wpvExpectedVt) return nullptr;
    if (wpvPlug != topCanvasIPlugView || !iframe) return nullptr;

    void* upv = (char*)iframe - upvSub;
    return guard(upv, "UPlugView") ? upv : nullptr;
}

bool viewLocalToScreen(void* uview, int32_t pt[2])
{
    if (!uview || !pt || !sym::trusted()) return false;
    auto fn = sym::fn<LocalToScreenFn>("UView::localToScreen");
    return fn && sehLocalToScreen(fn, uview, pt);
}

bool viewSetFrame(void* uview, const int32_t rect[4], bool update)
{
    if (!uview || !rect || !sym::trusted()) return false;
    auto fn = sym::fn<SetFrameFn>("UView::setFrame");
    return fn && sehSetFrame(fn, uview, rect, update);
}

namespace {
// What fitZoneView reads on each call, looked up once (the map is fixed once trusted; the first call follows
// findUPlugView, which checks that).
struct ZoneFitOffsets {
    int parent = -1, node = -1, frame = -1, flags = -1;
    uint32_t attached = 0;
    bool ok = false;
};

const ZoneFitOffsets& zoneFitOffsets()
{
    static const ZoneFitOffsets o = [] {
        ZoneFitOffsets r;
        r.parent = O("UView.parent");
        r.node = O("UView.node");
        r.frame = O("UINode.frame");
        r.flags = O("UView.flags");
        int a = O("UView.flag.attached");
        r.attached = a > 0 ? (uint32_t)a : 0;
        r.ok = r.parent > 0 && r.node > 0 && r.frame > 0 && r.flags > 0 && r.attached;
        return r;
    }();
    return o;
}

bool readNodeFrame(void* uview, const ZoneFitOffsets& o, int32_t frame[4])
{
    void* node = nullptr;
    return readPtr((char*)uview + o.node, &node) && node &&
           hooks::safeCopy((char*)node + o.frame, frame, sizeof(int32_t) * 4);
}

bool sameRect(const int32_t a[4], const int32_t b[4]) { return !memcmp(a, b, sizeof(int32_t) * 4); }
} // namespace

ZoneFit fitZoneView(void* topCanvasIPlugView, void* topCanvasFrame, ZoneViewFit* out)
{
    // Wrapper / container vtables (16.0.5: 0x36FCFF0 attached, 0x3761FC0 rebuildZone) come from verifyLayout's scan.
    uintptr_t wrapVt = g_zoneViewVt[0], contVt = g_zoneViewVt[1];
    if (!wrapVt || !contVt) return ZoneFit::NotZone;
    void* upv = findUPlugView(topCanvasIPlugView, topCanvasFrame);
    if (!upv) return ZoneFit::NotZone;
    const ZoneFitOffsets& o = zoneFitOffsets();
    if (!o.ok) return ZoneFit::NotZone;
    void* wrap = nullptr;
    void* cont = nullptr;
    uintptr_t vt = 0;
    // Only the direct parent and grandparent of the UPlugView, and only these two classes.
    if (!readPtr((char*)upv + o.parent, &wrap) || !wrap || !hooks::safeCopy(wrap, &vt, sizeof vt) || vt != wrapVt)
        return ZoneFit::NotZone;
    if (!readPtr((char*)wrap + o.parent, &cont) || !cont || !hooks::safeCopy(cont, &vt, sizeof vt) || vt != contVt)
        return ZoneFit::NotZone;
    uint32_t flags = 0;
    if (!hooks::safeCopy((char*)upv + o.flags, &flags, sizeof flags) || !(flags & o.attached))
        return ZoneFit::Pending;                    // not attached yet, or being removed (zone closing): leave it
    ZoneViewFit f;
    if (!readNodeFrame(cont, o, f.container) || !readNodeFrame(wrap, o, f.wrapper) || !readNodeFrame(upv, o, f.uplug))
        return ZoneFit::Pending;
    if (out) *out = f;
    int32_t want[4] = { 0, 0, f.wrapper[2] - f.wrapper[0], f.wrapper[3] - f.wrapper[1] };
    if (want[2] <= 0 || want[3] <= 0) return ZoneFit::Pending;   // zone not laid out yet: Cubase's own sizing still to come
    if (sameRect(f.uplug, want)) return ZoneFit::Settled;
    auto fn = sym::fn<SetFrameFn>("UView::setFrame");
    if (!fn) return ZoneFit::NotZone;
    return sehSetFrame(fn, upv, want, true) ? ZoneFit::Fitted : ZoneFit::Faulted;
}

bool viewAboveCanvas(void* view, void* canvasIPlugView, void* canvasFrame, int maxHops)
{
    int parentOff = O("UView.parent");
    void* cur = view && parentOff > 0 ? findUPlugView(canvasIPlugView, canvasFrame) : nullptr;
    for (int hop = 0; hop < maxHops && cur; ++hop) {
        void* parent = nullptr;
        if (!readPtr((char*)cur + parentOff, &parent)) return false;
        if (parent == view) return true;
        cur = parent;
    }
    return false;
}

bool findLowerZone(void* topCanvasIPlugView, void* topCanvasFrame, LowerZoneLayout& out)
{
    out = LowerZoneLayout{};
    void* upv = findUPlugView(topCanvasIPlugView, topCanvasFrame);
    if (!upv) return false;
    out.uplugView = upv;

    int parentOff = O("UView.parent");
    void* cur = upv;
    for (int hop = 0; hop < 16 && cur; ++hop) {
        if (isTypeOf(cur, "TabZoneView")) { out.lowerZone = cur; break; }
        void* par = nullptr;
        if (!readPtr((char*)cur + parentOff, &par)) break;
        cur = par;
    }
    if (!out.lowerZone) return false;

    void* content = nullptr;
    if (!readPtr((char*)out.lowerZone + parentOff, &content) || !content) return false;
    // The id first: the Right and the Left Zone are TabZoneViews too, and what holds them need not be a UContainer.
    if (viewId(content) != "item:content" || !guard(content, "UContainer")) return false;
    out.content = content;

    void* cnode = nullptr;
    void** data = nullptr;
    size_t byteSize = 0;
    if (!readPtr((char*)content + O("UView.node"), &cnode) || !cnode) return false;
    int chOff = O("UINode.children");
    if (!readPtr((char*)cnode + chOff, (void**)&data) || !data) return false;
    if (!hooks::safeCopy((char*)cnode + chOff + 8, &byteSize, sizeof byteSize)) return false;

    size_t count = byteSize / sizeof(void*);
    int ownerOff = O("UINode.owner");
    for (size_t i = 0; i < count && i < 32; ++i) {
        void* childNode = nullptr;
        void* owner = nullptr;
        if (!readPtr(data + i, &childNode) || !childNode) continue;
        if (!readPtr((char*)childNode + ownerOff, &owner) || !owner) continue;
        if (viewId(owner) == "item:editframe") { out.editFrame = owner; break; }
    }
    return out.lowerZone && out.content && out.editFrame;
}

bool readLowerZoneBounds(const LowerZoneLayout& lz, LowerZoneBounds& out)
{
    out = LowerZoneBounds{};
    if (!lz.lowerZone || !lz.content || !lz.editFrame || !sym::trusted()) return false;
    int32_t frC[4]{}, frL[4]{}, frE[4]{};
    SizeConstraints scC{};
    if (!readViewMetrics(lz.content, frC, scC) ||
        !readViewMetrics(lz.lowerZone, frL, out.scL) ||
        !readViewMetrics(lz.editFrame, frE, out.scE))
        return false;

    out.totalH   = (double)(frC[3] - frC[1]) - 4.0;   // flow-layout gap="4" in windowcomposerproject.xml
    out.curLower = (double)(frL[3] - frL[1]);
    out.minLower = out.scL.minH > 0 ? out.scL.minH : 388.0;
    out.minEdit  = out.scE.minH > 0 ? out.scE.minH : 150.0;
    out.maxLower = out.scL.maxH > 0 ? out.scL.maxH : 2500.0;
    if (out.totalH - out.minEdit < out.maxLower) out.maxLower = out.totalH - out.minEdit;
    if (out.maxLower < out.minLower) out.maxLower = out.minLower;
    return true;
}

bool applyLowerZoneHeight(const LowerZoneLayout& lz, double targetLowerH, double* appliedLowerH)
{
    if (!lz.lowerZone || !lz.content || !lz.editFrame || !sym::trusted()) return false;
    auto setSC = sym::fn<SetSizeConstraintsFn>("UView::setSizeConstraints");
    int relayoutSlot = O("UContainer.vslot.relayout");
    if (!setSC || relayoutSlot <= 0) return false;

    LowerZoneBounds b{};
    if (!readLowerZoneBounds(lz, b)) return false;

    double newLowerH = targetLowerH;
    if (newLowerH < b.minLower) newLowerH = b.minLower;
    if (newLowerH > b.maxLower) newLowerH = b.maxLower;
    double newEditH = b.totalH - newLowerH;
    if (newEditH < b.minEdit) newEditH = b.minEdit;

    SizeConstraints nextL = b.scL; nextL.sizeH = newLowerH;
    SizeConstraints nextE = b.scE; nextE.sizeH = newEditH;

    if (!sehSetSizeConstraints(setSC, lz.lowerZone, &nextL)) { CU_LOGE("lowerZone: setSizeConstraints(lower) faulted"); return false; }
    if (!sehSetSizeConstraints(setSC, lz.editFrame, &nextE)) { CU_LOGE("lowerZone: setSizeConstraints(edit) faulted"); return false; }
    if (!sehRelayout(lz.content, relayoutSlot)) { CU_LOGE("lowerZone: relayout faulted"); return false; }

    if (appliedLowerH) {
        int32_t frL2[4]{};
        SizeConstraints scL2{};
        if (readViewMetrics(lz.lowerZone, frL2, scL2)) *appliedLowerH = (double)(frL2[3] - frL2[1]);
        else *appliedLowerH = newLowerH;
    }
    return true;
}

void* lowerZoneOfPersistency(void* persistency)
{
    if (!persistency || !sym::trusted()) return nullptr;
    int off = O("LowerZoneHeightPersistency.lowerZone");
    void* lz = nullptr;
    return (off > 0 && readPtr((char*)persistency + off, &lz)) ? lz : nullptr;
}

void* containerOfResizeHandler(void* resizeHandler)
{
    if (!resizeHandler || !sym::trusted()) return nullptr;
    int off = O("InnerResizeHandler.container");
    void* c = nullptr;
    return (off > 0 && readPtr((char*)resizeHandler + off, &c)) ? c : nullptr;
}

bool isResizeHandlerDragging(void* resizeHandler)
{
    if (!resizeHandler || !sym::trusted()) return false;
    int off = O("InnerResizeHandler.dragging");
    uint8_t flag = 0;
    return off > 0 && hooks::safeCopy((char*)resizeHandler + off, &flag, sizeof flag) && flag != 0;
}

// The effect node is named after the plugin's class ID ("ED57BD72..."); the display
// name lives in the plugin's own factory. The edit controller's vtable sits inside the
// plugin module, so ask that module's GetPluginFactory for the class with this CID.
namespace {
std::string hexOf(const unsigned char* b, bool guidOrder)
{
    static const int order[16] = { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
    char out[33];
    for (int i = 0; i < 16; ++i) snprintf(out + 2 * i, 3, "%02X", b[guidOrder ? order[i] : i]);
    return out;
}

std::string upperHex(std::string s)
{
    std::string r;
    for (char c : s) if (isxdigit((unsigned char)c)) r += (char)toupper((unsigned char)c);
    return r;
}

std::map<std::string, std::string> g_pluginNames;   // CID hex (both byte orders) -> class name
std::map<HMODULE, bool> g_scannedModules;            // factories already read
ULONGLONG g_lastFullScan = 0;

// SEH frame of its own: a foreign factory must not fault into Cubase (it cannot catch damage that shows later).
// The factory is borrowed, never released: Cubase keeps the pointer from its own GetPluginFactory call without a
// reference of its own (module object +0x220), and some modules (Cubase Plug-in
// Set) return their singleton without addRef, so a release here destroys the factory Cubase still uses. Each module
// is read once, so an SDK-style factory keeps at most one extra reference.
using GetFactory = void* (*)();
struct PClassInfo { unsigned char cid[16]; int32_t card; char category[32]; char name[64]; };
int readFactory(GetFactory gf, PClassInfo* out, int cap)
{
    __try {
        void* f = gf();
        if (!f) return 0;
        int n = vcall<int32_t>(f, 4);                                  // countClasses
        int k = 0;
        for (int i = 0; i < n && k < cap; ++i)
            if (vcall<int32_t>(f, 5, (int32_t)i, &out[k]) == 0) ++k;   // getClassInfo
        return k;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

void scanModule(HMODULE m)
{
    if (!m || m == GetModuleHandleW(nullptr) || g_scannedModules.count(m)) return;
    g_scannedModules[m] = true;
    auto gf = (GetFactory)GetProcAddress(m, "GetPluginFactory");
    if (!gf) return;
    static PClassInfo ci[512];
    int n = readFactory(gf, ci, 512);
    if (n < 0) {
        wchar_t p[MAX_PATH]{}; GetModuleFileNameW(m, p, MAX_PATH);
        CU_LOGW("plugin names: factory of %s faulted", narrow(p).c_str());
        return;
    }
    for (int i = 0; i < n; ++i) {
        std::string name(ci[i].name, strnlen(ci[i].name, sizeof ci[i].name));
        if (name.empty()) continue;
        g_pluginNames.emplace(hexOf(ci[i].cid, false), name);
        g_pluginNames.emplace(hexOf(ci[i].cid, true), name);
    }
}

// Every loaded module that exports a VST factory (plugins Cubase loaded itself).
void scanAllModules()
{
    HMODULE mods[2048];
    DWORD bytes = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &bytes)) return;
    for (DWORD i = 0; i < bytes / sizeof(HMODULE) && i < 2048; ++i) scanModule(mods[i]);
}

std::string factoryName(void* controller, const std::string& cidHex)
{
    auto it = g_pluginNames.find(cidHex);
    if (it != g_pluginNames.end()) return it->second;
    // 1. the module the edit controller's code lives in (cheap, usually right)
    HMODULE m = nullptr;
    void* vt = controller ? *(void**)controller : nullptr;
    if (vt && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                 (LPCWSTR)vt, &m))
        scanModule(m);
    it = g_pluginNames.find(cidHex);
    if (it != g_pluginNames.end()) return it->second;
    // 2. wrapped plugins (controller code in a shell/adapter module): every factory
    //    in the process. New modules only, and at most every 2 s.
    ULONGLONG now = GetTickCount64();
    if (now - g_lastFullScan > 2000) {
        g_lastFullScan = now;
        scanAllModules();
        it = g_pluginNames.find(cidHex);
        if (it != g_pluginNames.end()) return it->second;
        static std::map<std::string, bool> reported;
        if (!reported[cidHex]) {
            reported[cidHex] = true;
            wchar_t p[MAX_PATH]{};
            if (m) GetModuleFileNameW(m, p, MAX_PATH);
            CU_LOGW("plugin names: no factory class for %s (controller %p in %s)", cidHex.c_str(), controller,
                    m ? narrow(p).c_str() : "?");
        }
    }
    return {};   // not cached: retried when more plugins are loaded
}
} // namespace

// First run of exactly 32 hex digits in s ("" if none).
std::string cidIn(const std::string& s)
{
    size_t i = 0;
    while (i < s.size()) {
        size_t j = i;
        while (j < s.size() && isxdigit((unsigned char)s[j])) ++j;
        if (j - i == 32) return upperHex(s.substr(i, 32));
        i = j + 1;
    }
    return {};
}

std::string valueToString(void* v);

namespace {
void* effectTypeValue(void* slot);
} // namespace

std::string effectName(void* e, void* slot)
{
    std::string node = nodeName(e);
    std::string hex = cidIn(node);
    std::string n = hex.empty() ? std::string() : factoryName(effectEditController(e), hex);
    if (n.empty() && slot) {
        if (void* et = effectTypeValue(slot)) {
            std::string sv = valueToString(et);
            if (!sv.empty() && cidIn(sv).empty()) {
                n = std::move(sv);
                if (!hex.empty()) g_pluginNames.emplace(hex, n);
            }
        }
    }
    if (n.empty() && !slot && e && isTypeOfCached(e, "PDeviceNode")) {
        int devNameOff = O("PDeviceNode.deviceName");
        int strOff = O("StringValue.string");
        if (devNameOff > 0 && strOff > 0) {
            std::string dn = fstringText((char*)e + devNameOff + strOff);
            if (!dn.empty() && cidIn(dn).empty()) n = std::move(dn);
        }
    }
    if (n.empty() && (!slot || hex.empty()) && !node.empty()) return node;
    if (n.empty() && slot && !hex.empty()) {
        static std::map<std::string, bool> missed;
        if (!missed[hex]) {
            missed[hex] = true;
            CU_LOGW("plugin name: no readable name for CID %s (node '%s'); using slot fallback",
                    hex.c_str(), node.c_str());
        }
    }
    return n;
}

// ---------------------------------------------------------------- plug-in selector
namespace {
using OpenSelectorFn = int32_t(__fastcall*)(int64_t*, const int32_t*, void*, void*, int32_t, const void*);

// Plain frames (no C++ unwinding) so __try can wrap calls into Cubase that have
// not been exercised at runtime yet: a fault is logged instead of taking Cubase down.
int sehOpenSelector(OpenSelectorFn open, int64_t* store, const int32_t* pt, void* value, int32_t kind)
{
    // MSVC x64 std::function<void()> is 64 bytes; all zero = empty, which Cubase skips (impl at +0x38).
    alignas(16) unsigned char noCallback[64] = {};
    __try { return open(store, pt, value, nullptr, kind, noCallback); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

void sehCloseSelector(void (__fastcall* close)(int64_t*), int64_t* store)
{
    __try { close(store); }
    __except (EXCEPTION_EXECUTE_HANDLER) { *store = 0; }
}

bool sehMousePos(void* iface, int slot, int32_t* pt)
{
    __try { vcall<void*>(iface, slot, pt); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void* effectTypeValue(void* slot)
{
    if (!slot || !guard(slot, "APluginSlot")) return nullptr;
    int off = O("APluginSlot.value.effectType");
    void* v = off > 0 ? (char*)slot + off : nullptr;
    return guard(v, "VstEffectTypeValue") ? v : nullptr;
}
} // namespace

// Popup id (Cubase keeps a pointer to it while the popup is open and zeroes it on a pick)
// and the slot the open popup writes into.
int64_t g_popupId = 0;
void*   g_popupSlot = nullptr;
bool    g_selectorFaulted = false;   // a fault inside Cubase's selector code disables it for the session

bool selectorAvailable()
{
    return !g_selectorFaulted && sym::get("PluginSelector::open") && sym::get("PluginSelector::close") &&
           sym::get("gDesktop") && O("APluginSlot.value.effectType") > 0;
}

// Is our popup still on screen? Cubase zeroes the id on a pick but not when the popup is
// dismissed (Esc, click elsewhere), so ask the desktop the way PluginSelector::close does.
// Unknown (symbols missing) counts as open, which keeps the old behaviour.
bool selectorStillOpen()
{
    if (!g_popupId) return false;
    auto find = sym::fn<FindWindowFn>("UDesktop::findWindow");
    uintptr_t vt = sym::get("PopupTreeControlWindowFilter::vftable");
    auto desk = (void**)sym::get("gDesktop");
    if (!find || !vt || !desk || !*desk) return true;
    struct { uintptr_t vt; int64_t id; } filter{ vt, g_popupId };
    void* w = sehFindWindow(find, *desk, &filter);
    if (w == (void*)-1) { CU_LOGW("plug-in selector: window lookup faulted"); return true; }
    if (!w) { g_popupId = 0; g_popupSlot = nullptr; }
    return w != nullptr;
}

void* selectorOpenFor() { return selectorStillOpen() ? g_popupSlot : nullptr; }

void closeSelector()
{
    auto close = sym::fn<void(__fastcall*)(int64_t*)>("PluginSelector::close");
    if (g_popupId && close) sehCloseSelector(close, &g_popupId);
    g_popupId = 0;
    g_popupSlot = nullptr;
}

int slotToggleSelector(void* slot, int kind)
{
    if (selectorStillOpen()) {
        void* was = g_popupSlot;
        closeSelector();
        if (was == slot) return 1;           // second click on the same slot closes it, as in Cubase
    }
    return slotOpenSelector(slot, kind) ? 0 : -1;
}

bool mouseScreenPos(int32_t pt[2])
{
    if (!pt || !sym::trusted()) return false;
    auto desk = (void**)sym::get("gDesktop");
    int ifaceOff = O("UDesktop.mouseIface");
    int slot = O("UDesktop.vslot.mousePosition");
    if (!desk || !*desk || ifaceOff <= 0 || slot <= 0) return false;
    pt[0] = pt[1] = 0;
    return sehMousePos((char*)*desk + ifaceOff, slot, pt);
}

bool slotOpenSelector(void* slot, int kind)
{
    if (!selectorAvailable()) return false;
    auto open = sym::fn<OpenSelectorFn>("PluginSelector::open");
    auto desk = (void**)sym::get("gDesktop");
    void* value = effectTypeValue(slot);
    if (!open || !desk || !*desk || !value) {
        CU_LOGW("plug-in selector unavailable (fn %d, desktop %d, value %d)", open != nullptr,
                desk && *desk, value != nullptr);
        return false;
    }
    // Anchor at the mouse, as the Modulators zone does: the point is in Cubase's own
    // screen units, which Win32 coordinates are not under display scaling.
    int32_t pt[2] = { 0, 0 };
    if (!sehMousePos((char*)*desk + O("UDesktop.mouseIface"), O("UDesktop.vslot.mousePosition"), pt)) {
        g_selectorFaulted = true;
        CU_LOGE("plug-in selector: mouse position faulted - selector disabled until Cubase restarts");
        return false;
    }
    int r = sehOpenSelector(open, &g_popupId, pt, value, kind);   // closes our previous popup first
    g_popupSlot = r == 0 ? slot : nullptr;
    if (r < 0) {
        g_selectorFaulted = true;
        g_popupId = 0;
        CU_LOGE("plug-in selector: open faulted - selector disabled until Cubase restarts");
    } else if (r == 1) CU_LOGW("plug-in selector: value rejected");
    return r == 0;
}

// ---------------------------------------------------------------- selection
bool addSelectionListener(void* l)
{
    auto get = sym::fn<void* (__fastcall*)()>("MSelection::listeners");
    auto add = sym::fn<bool(__fastcall*)(void*, void*)>("ListenerList::add");
    void* list = get ? get() : nullptr;
    return list && add && add(list, l);
}

bool removeSelectionListener(void* l)
{
    auto get = sym::fn<void* (__fastcall*)()>("MSelection::listeners");
    auto rem = sym::fn<bool(__fastcall*)(void*, void*)>("ListenerList::remove");
    void* list = get ? get() : nullptr;
    return list && rem && rem(list, l);
}

// ---------------------------------------------------------------- controllers
// A UValueContainer constructed by Cubase's own ctor, with cloned vtables so we
// can intercept value changes, conditions and destruction. Our hooks live in
// the bytes after Cubase's 0xC0-byte object.
namespace {
std::once_flag g_vtOnce;
void* g_vtPrimary[64];
void* g_vtICtrl[32];
using OnValueFn = void(__fastcall*)(void*, void*, int32_t);
using CondFn    = bool(__fastcall*)(void*, const char*);
using DtorFn    = void* (__fastcall*)(void*, uint32_t);
OnValueFn g_origOnValue;
CondFn    g_origCond;
DtorFn    g_origDtor;

void __fastcall ovOnValue(void* self, void* value, int32_t msg)
{
    g_origOnValue(self, value, msg);
    if (msg == 1 && value) {
        auto* h = controllerHooks(self);
        if (h->onValue) h->onValue(self, at<int32_t>(value, sym::off("BindingValue.tag")));
    }
}

bool __fastcall ovCond(void* ictrl, const char* name)
{
    void* self = (char*)ictrl - 0x10;
    auto* h = controllerHooks(self);
    if (h->checkCondition) {
        int r = h->checkCondition(self, name);
        if (r >= 0) return r != 0;
    }
    return g_origCond(ictrl, name);
}

void* __fastcall ovDtor(void* self, uint32_t flags)
{
    auto* h = controllerHooks(self);
    if (h->destroyed) h->destroyed(self);
    return g_origDtor(self, flags);
}
} // namespace

void* controllerCreate(const ControllerHooks& hooks)
{
    auto ctor = sym::fn<void(__fastcall*)(void*)>("UValueContainer::ctor");
    if (!ctor) return nullptr;
    const int size = O("UValueContainer.size");
    // Cubase deletes through its own scalar deleting dtor -> operator delete -> ucrt free.
    // We use the same ucrt heap (/MD), so plain operator new is compatible.
    char* mem = static_cast<char*>(::operator new(size + sizeof(ControllerHooks)));
    memset(mem, 0, size + sizeof(ControllerHooks));
    ctor(mem);
    std::call_once(g_vtOnce, [&] {
        int np = O("UValueContainer.primarySlots"), ni = O("UValueContainer.icontrollerSlots");
        memcpy(g_vtPrimary, *(void***)mem, np * sizeof(void*));
        memcpy(g_vtICtrl, *(void***)(mem + 0x10), ni * sizeof(void*));
        int sv = O("FController.vslot.onValueChanged"), sc = O("IController.vslot.checkCondition");
        g_origOnValue = (OnValueFn)g_vtPrimary[sv]; g_vtPrimary[sv] = (void*)&ovOnValue;
        g_origDtor = (DtorFn)g_vtPrimary[4];        g_vtPrimary[4] = (void*)&ovDtor;
        g_origCond = (CondFn)g_vtICtrl[sc];         g_vtICtrl[sc] = (void*)&ovCond;
    });
    *(void***)mem = g_vtPrimary;
    *(void***)(mem + 0x10) = g_vtICtrl;
    *controllerHooks(mem) = hooks;
    return mem;
}

ControllerHooks* controllerHooks(void* c)
{
    return reinterpret_cast<ControllerHooks*>((char*)c + O("UValueContainer.size"));
}

void* controllerIController(void* c) { return c ? (char*)c + 0x10 : nullptr; }

void controllerRelease(void* c) { if (c) vcall<uint32_t>(c, 2); }

void* controllerAddValue(void* c, int tag, const char* name)
{
    auto f = sym::fn<void* (__fastcall*)(void*, void*, int32_t, const char*)>("UValueContainer::addValue");
    return (f && c) ? f(c, c, tag, name) : nullptr;
}

void* controllerAddString(void* c, int tag, const char* name)
{
    auto ctor = sym::fn<void* (__fastcall*)(void*, const char16_t*)>("Binding::StringValue::ctor");
    auto add = sym::fn<void* (__fastcall*)(void*, void*, void*, int32_t, const char*)>("UValueContainer::addParameter");
    if (!ctor || !add || !c) return nullptr;
    // Cubase allocates these with its operator new (ucrt heap, the CRT we share) and the
    // container owns the initial reference, exactly like the values addValue makes.
    void* v = ctor(::operator new(O("StringValue.size")), nullptr);
    return add(c, v, c, tag, name);
}

void* controllerAddInt(void* c, int tag, const char* name, int min, int max)
{
    auto ctor = sym::fn<void* (__fastcall*)(void*, int32_t, int32_t)>("Binding::IntValue::ctor");
    auto add = sym::fn<void* (__fastcall*)(void*, void*, void*, int32_t, const char*)>("UValueContainer::addParameter");
    if (!ctor || !add || !c) return nullptr;
    // Same ownership as controllerAddString; the size is Cubase's own IntValue allocation.
    void* v = ctor(::operator new(O("IntValue.size")), min, max);
    return add(c, v, c, tag, name);
}

void* controllerAddScroll(void* c, int tag, const char* name)
{
    auto ctor = sym::fn<void* (__fastcall*)(void*)>("UScrollValue::ctor");
    auto add = sym::fn<void* (__fastcall*)(void*, void*, void*, int32_t, const char*)>("UValueContainer::addParameter");
    int sz = O("UScrollValue.size");
    if (!ctor || !add || !c || sz <= 0) return nullptr;
    // Same ownership as controllerAddString; Cubase's own allocation size. The range stays empty until a scroll view bound to the
    // value has laid out: the view sets it, and a value set before that is cut to it.
    void* v = ctor(::operator new((size_t)sz));
    return add(c, v, c, tag, name);
}

void* controllerAddInt(void* c, int tag, const char* name, int32_t minVal, int32_t maxVal, int32_t defVal)
{
    auto ctor = sym::fn<void* (__fastcall*)(void*, int32_t, int32_t, int32_t)>("Binding::IntDefValue::ctor");
    auto add = sym::fn<void* (__fastcall*)(void*, void*, void*, int32_t, const char*)>("UValueContainer::addParameter");
    int sz = O("IntDefValue.size");
    if (!ctor || !add || !c || sz <= 0) return nullptr;
    if (minVal > maxVal) { int32_t tmp = minVal; minVal = maxVal; maxVal = tmp; }
    if (defVal < minVal) defVal = minVal;
    if (defVal > maxVal) defVal = maxVal;
    void* v = ctor(::operator new((size_t)sz), minVal, maxVal, defVal);
    if (!v) return nullptr;
    // IntDefValue::ctor initializes current value to minVal; move to defVal before attaching to
    // the container so no spurious onValueChanged fires during setup.
    if (defVal != minVal) valueSetInt(v, defVal);
    return add(c, v, c, tag, name);
}

std::string valueGetString(void* v) { return v ? fstringText((char*)v + O("StringValue.text")) : std::string(); }

namespace {
using StringValueSetFn = void (__fastcall*)(void*, const wchar_t*);
bool sehValueSetString(StringValueSetFn fn, void* v, const wchar_t* text)
{
    __try { fn(v, text); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
} // namespace

bool valueSetString(void* v, const std::string& utf8)
{
    auto fn = sym::fn<StringValueSetFn>("Binding::StringValue::setString");
    if (!v || !fn || !sym::trusted()) return false;
    std::wstring w = widen(utf8);
    return sehValueSetString(fn, v, w.c_str());
}

std::string valueToString(void* v)
{
    if (!v || !sym::trusted()) return {};
    int slot = O("IValue.vslot.toString");
    if (slot <= 0) return {};
    wchar_t buf[128]{};
    return sehValueToString(v, slot, buf) ? narrow(buf) : std::string();
}

namespace {
int sehValueGetInt(void* v, int slot)
{
    __try { return vcall<int32_t>((char*)v + 0x10, slot); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool sehValueSetInt(void* v, int slot, int32_t x)
{
    __try { vcall<void>((char*)v + 0x10, slot, x); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
} // namespace

int valueGetInt(void* v)
{
    int slot = O("IValue.vslot.getInt");
    return (v && slot > 0) ? sehValueGetInt(v, slot) : 0;
}

bool valueSetInt(void* v, int x)
{
    int slot = O("IValue.vslot.setInt");
    return (v && slot > 0) && sehValueSetInt(v, slot, (int32_t)x);
}

// ---------------------------------------------------------------- AppUI scene colours
namespace {
using SceneInstanceFn = uint8_t* (__fastcall*)();
bool sehSceneColors(SceneInstanceFn inst, int first, int count, uint32_t* out, uint32_t* base)
{
    __try {
        uint8_t* app = inst();
        if (!app) return false;
        void* scene = app + O("AppScene.scene");
        *base = vcall<uint32_t>(scene, O("Scene.vslot.getSceneColor"));
        if (!*base) return false;                       // scene not set up yet
        void* algo = vcall<void*>(scene, O("Scene.vslot.getAlgorithm"));
        if (!algo) return false;
        for (int i = 0; i < count; ++i)
            out[i] = vcall<uint32_t>(algo, O("Algorithm.vslot.getColor"), (uint16_t)(first + i));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool g_sceneFaulted = false;
} // namespace

bool sceneColors(int first, int count, uint32_t* out, uint32_t* sceneBase)
{
    uint32_t base = 0;
    if (sceneBase) *sceneBase = 0;
    if (g_sceneFaulted || first < 0 || count <= 0 || !out || !sym::trusted()) return false;   // vslots: the trusted build only
    auto inst = sym::fn<SceneInstanceFn>("AppScene::instance");
    if (!inst || O("Algorithm.vslot.getColor") <= 0) return false;
    if (!sehSceneColors(inst, first, count, out, &base)) {
        if (base) { g_sceneFaulted = true; CU_LOGE("scene colours: fault while reading, disabled until restart"); }
        return false;
    }
    if (sceneBase) *sceneBase = base;
    return true;
}

namespace {
int sehSceneState(SceneInstanceFn inst, SceneState& s)      // 1 read, 0 not set up yet, -1 fault
{
    __try {
        uint8_t* app = inst();
        if (!app) return 0;
        void* scene = app + O("AppScene.scene");
        s.base = vcall<uint32_t>(scene, O("Scene.vslot.getSceneColor"));
        if (!s.base) return 0;                          // scene not set up yet
        void* algo = vcall<void*>(scene, O("Scene.vslot.getAlgorithm"));
        if (!algo) return 0;
        s.mode = vcall<int32_t>(algo, O("Algorithm.vslot.getMode"));
        float c = 0.5f;
        vcall<float*>(algo, O("Algorithm.vslot.getContrast"), &c);   // writes *out, returns out
        s.contrast = c;
        s.fg = vcall<uint32_t>(algo, O("Algorithm.vslot.getFg"));
        s.bg = vcall<uint32_t>(algo, O("Algorithm.vslot.getBg"));
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
} // namespace

int sceneState(SceneState& s)
{
    s = SceneState{};
    if (g_sceneFaulted || !sym::trusted()) return -1;
    auto inst = sym::fn<SceneInstanceFn>("AppScene::instance");
    if (!inst || O("Algorithm.vslot.getBg") <= 0 || O("Algorithm.vslot.getContrast") <= 0) return -1;
    int r = sehSceneState(inst, s);
    if (r < 0) { s = SceneState{}; g_sceneFaulted = true; CU_LOGE("scene state: fault while reading, disabled until restart"); }
    return r;
}

const int8_t* sceneRoleOffsets(int* count)
{
    static const int8_t* table = nullptr;
    static bool tried = false;
    if (!tried && sym::trusted()) {
        tried = true;
        // int8 roleOffset(u16 role): movzx eax,cx; lea rcx,[rip+table]; movzx eax,byte ptr [rax+rcx]; ret
        static const uint8_t head[] = { 0x0F, 0xB7, 0xC1, 0x48, 0x8D, 0x0D };
        static const uint8_t tail[] = { 0x0F, 0xB6, 0x04, 0x08, 0xC3 };
        const auto& img = hooks::host();
        uintptr_t f = sym::get("Algorithm::roleOffset");
        int n = O("Algorithm.roleCount");
        if (f && hooks::isCodeAddr(f) && n > 0 && !memcmp((const void*)f, head, sizeof head) &&
            !memcmp((const void*)(f + 10), tail, sizeof tail)) {
            uintptr_t t = hooks::rel32(f + 3, 3, 7);
            if (t >= img.base && t + n <= img.base + img.size) table = (const int8_t*)t;
        }
        if (table) CU_LOGI("scene role offsets: %d roles at rva %llx", n, (unsigned long long)((uintptr_t)table - img.base));
        else CU_LOGW("scene role offsets: not found, built-in offsets used");
    }
    if (count) *count = table ? O("Algorithm.roleCount") : 0;
    return table;
}

namespace {
using LanguageFn = int32_t (__fastcall*)();
int sehLanguage(LanguageFn fn)
{
    __try { return fn(); } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
} // namespace

int uiLanguage()
{
    static int cached = -2;   // -2 unread, >= 0 Cubase UI language (constant for process lifetime), -1 unmapped
    if (cached >= 0) return cached;
    if (!sym::trusted()) return -1;
    static LanguageFn fn = sym::fn<LanguageFn>("Localization::getLanguage");
    if (!fn) { cached = -1; return -1; }
    int r = sehLanguage(fn);
    if (r >= 0) cached = r;
    return r;
}

// ---------------------------------------------------------------- track Inspector sections
// No inner fault handler around Cubase calls here: every caller runs under callCore / callMod (runtime.h), whose guard
// judges a fault (Cubase's unstable mode, the UpdateHandler lock) instead of swallowing it. Plain memory reads only
// go through hooks::safeCopy.
namespace {
enum InspectorVt { kVtModel, kVtItem, kVtFilter, kVtController };

// The section list's model: the CustomSettings model whose focus path is project:leftzone:inspectoraudio.
const char* const kInspectorModelPath[] = { "project", "leftzone", "inspectoraudio" };

using ModelCacheFn = void* (__fastcall*)();

void* callModelCache(ModelCacheFn fn)
{
    return fn();
}

// ModelCache: std::map<std::string, model> (same MSVC STL as Cubase, /MD release); read only. The models whose focus
// path is `want` (n segments), at most maxOut of them; their count.
int findModels(void* cache, int mapOff, int pathSlot, const char* const* want, size_t n, void** out, int maxOut)
{
    const auto& models = *reinterpret_cast<const std::map<std::string, void*>*>((char*)cache + mapOff);
    if (models.size() > 4096) return 0;
    int found = 0;
    for (const auto& kv : models) {
        void* m = kv.second;
        if (!m || *(uintptr_t*)m != g_inspectorVt[kVtModel]) continue;
        const auto* path = vcall<const std::vector<std::string>*>(m, pathSlot);
        if (!path || path->size() != n) continue;
        bool same = true;
        for (size_t i = 0; i < path->size() && same; ++i) same = (*path)[i] == want[i];
        if (same && found < maxOut) out[found++] = m;
    }
    return found;
}

void* findInspectorModel(void* cache, int mapOff, int pathSlot)
{
    void* m = nullptr;
    return findModels(cache, mapOff, pathSlot, kInspectorModelPath, std::size(kInspectorModelPath), &m, 1) ? m : nullptr;
}

// The ref-counted Cubase objects of this framework release through their virtual base: object + 8 + vbtable[1].
void releaseVb(void* o)
{
    char* vbt = *(char**)((char*)o + 8);
    char* sub = (char*)o + 8 + *(int32_t*)(vbt + 4);
    vcall<uint32_t>(sub, 2);
}

void* modelRoot(void* model, int slot)
{
    void* root = nullptr;
    vcall<void**>(model, slot, &root);
    return root;
}

// Cubase's ItemFocusIDFilter on our stack: { vtable, std::string focus id } (0x36B5AD0 compares item->focusId()).
struct FocusIdFilter {
    uintptr_t vt;
    std::string id;
};

void* findChildItem(void* root, int slot, FocusIdFilter* f)
{
    return vcall<void*>(root, slot, f);
}

// 1 equal, 0 differs (set when `set`), -1 fault.
int itemCondition(void* item, int getSlot, int setSlot, const std::string* want, bool set)
{
    if (*(uintptr_t*)item != g_inspectorVt[kVtItem]) return -1;
    const auto* cur = vcall<const std::string*>(item, getSlot);
    if (cur && *cur == *want) return 1;
    if (set) vcall<void>(item, setSlot, want);
    return 0;
}

bool inspectorOffsets(int& mapOff, int& pathSlot, int& rootSlot, int& findSlot, int& condSlot, int& setSlot)
{
    mapOff = O("CustomSettings.ModelCache.models");
    pathSlot = O("CustomSettings.Model.vslot.focusPath");
    rootSlot = O("CustomSettings.Model.vslot.getRoot");
    findSlot = O("CustomSettings.Item.vslot.findChild");
    condSlot = O("CustomSettings.Item.vslot.condition");
    setSlot = O("CustomSettings.Item.vslot.setCondition");
    return mapOff > 0 && pathSlot > 0 && rootSlot > 0 && findSlot > 0 && condSlot > 0 && setSlot > 0;
}
} // namespace

bool trackQcLayoutOk() { return sym::trusted() && verifyLayout() && g_trackQcLayout == 1; }

// ---------------------------------------------------------------- track modulators
std::vector<void*> modulatorSlots(void* ch)
{
    std::vector<void*> out;
    int off = O("VSTChannel.modulators");
    if (!ch || off <= 0 || !guard(ch, "VSTChannel")) return out;
    void* folder = at(ch, off);
    if (!folder || !guard(folder, "ASlotFolder")) return out;
    int n = nodeChildCount(folder);
    for (int i = 0; i < n && i < 64; ++i)
        if (void* s = nodeChild(folder, i); s && guard(s, "APluginSlot")) out.push_back(s);
    return out;
}

bool modulatorsAvailable()
{
    return !g_modFaulted && sym::trusted() && verifyLayout() && g_modLayout == 1 && g_modServiceVt && g_modContextVt &&
           sym::get("Modulators::iservice") && sym::get("ModulatorsUIContext::ctor") &&
           sym::get("ModulatorsUIContext::dtor") && sym::get("Modulators::openBreakout") &&
           O("VSTChannel.modulators") > 0 && O("ModulatorsUIContext.size") == 0x70;
}

namespace {
using ModServiceFn = void* (__fastcall*)();

void* sehModService(ModServiceFn fn)
{
    __try { return fn(); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

// The IService subobject of Modulators::Service, only when its vtable is the verified one.
void* modService()
{
    if (!modulatorsAvailable()) return nullptr;
    void* is = sehModService(sym::fn<ModServiceFn>("Modulators::iservice"));
    if (!is) { g_modFaulted = true; CU_LOGE("modulators: service accessor faulted or returned nothing: modulator calls off until Cubase restarts"); return nullptr; }
    uintptr_t vt = 0;
    if (!hooks::safeCopy(is, &vt, sizeof vt) || vt != g_modServiceVt) {
        static bool logged = false;
        if (!logged) { logged = true; CU_LOGW("modulators: service %p has vtable %p, not Service's IService %p", is, (void*)vt, (void*)g_modServiceVt); }
        return nullptr;
    }
    return is;
}

int sehModRemove(void* is, int vs, void* slot, bool checkOnly)
{
    __try { return vcall<bool>(is, vs, slot, checkOnly) ? 1 : 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

int sehModMove(void* is, int vs, void* src, void* dst, bool checkOnly)
{
    __try { return vcall<bool>(is, vs, src, dst, false, checkOnly) ? 1 : 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

using CtxCtorFn = void* (__fastcall*)(void*, void*);
using CtxDtorFn = void (__fastcall*)(void*);
using OpenBreakoutFn = void* (__fastcall*)(void*);

// -1 = faulted while the context was built (nothing to destroy), -2 = faulted later (the context was built),
// -3 = the context is not a ModulatorsUIContext after its ctor (left alone: nothing of it is called).
void* sehOpenBreakout(CtxCtorFn ctor, CtxDtorFn dtor, OpenBreakoutFn open, uintptr_t ctxVt, void* root, void* trackEvent,
                      int& fault)
{
    alignas(16) unsigned char ctx[0x80] = {};
    fault = 0;
    __try { ctor(ctx, root); }
    __except (EXCEPTION_EXECUTE_HANDLER) { fault = -1; return nullptr; }
    if (*reinterpret_cast<uintptr_t*>(ctx) != ctxVt) { fault = -3; return nullptr; }
    void* w = nullptr;
    __try {
        *reinterpret_cast<bool*>(ctx + O("ModulatorsUIContext.keepTrack")) = true;
        *reinterpret_cast<void**>(ctx + O("ModulatorsUIContext.track")) = trackEvent;
        w = open(ctx);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { fault = -2; w = nullptr; }
    __try { dtor(ctx); }
    __except (EXCEPTION_EXECUTE_HANDLER) { fault = -2; }
    return w;
}
} // namespace

int modulatorRemove(void* slot, bool checkOnly)
{
    void* is = modService();
    if (!is || !slot || !guard(slot, "APluginSlot")) return -1;
    int r = sehModRemove(is, O("ModService.vslot.removeModulator"), slot, checkOnly);
    if (r < 0) { g_modFaulted = true; CU_LOGE("modulators: remove faulted (slot %p, checkOnly %d): modulator calls off until Cubase restarts", slot, checkOnly); }
    return r;
}

int modulatorMove(void* src, void* dst, bool checkOnly)
{
    void* is = modService();
    if (!is || !src || !dst || !guard(src, "APluginSlot") || !guard(dst, "APluginSlot")) return -1;
    int r = sehModMove(is, O("ModService.vslot.moveModulator"), src, dst, checkOnly);
    if (r < 0) { g_modFaulted = true; CU_LOGE("modulators: move faulted (%p -> %p, checkOnly %d): modulator calls off until Cubase restarts", src, dst, checkOnly); }
    return r;
}

// ---- modulation learn (batch 2)
namespace {
// Model::Connection as startLearn / stopLearn take it (0x40 B); the template Cubase's card "+" passes
// (AddConnectionController::onValueChanged 0x1BEB0B0): no source / target, depth 0.25 (its constant at 0x41C1A28),
// bipolar, on, no extra object.
struct ModConnection {
    ModParam source{ 0, -1, 0 };
    ModParam target{ 0, -1, 0 };
    double   depth = 0.25;
    int32_t  polarity = 0;
    uint8_t  active = 1;
    uint8_t  pad1[3]{};
    uint8_t  flag30 = 0;
    uint8_t  pad2[7]{};
    void*    extra = nullptr;
};
static_assert(sizeof(ModParam) == 16 && sizeof(ModConnection) == 0x40 && offsetof(ModConnection, depth) == 0x20 &&
              offsetof(ModConnection, active) == 0x2C && offsetof(ModConnection, flag30) == 0x30 &&
              offsetof(ModConnection, extra) == 0x38, "Model::Connection layout");

struct RawVec { ModParam* first; ModParam* last; ModParam* end; };

int64_t sehDeviceId(void* inst, int vs, bool& ok)
{
    ok = true;
    __try { return vcall<int64_t>(inst, vs); }
    __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; return 0; }
}

bool sehSources(void* is, int vs, RawVec* out, int64_t id)
{
    __try { vcall<void*>(is, vs, out, id); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehStartLearn(void* is, int vs, const ModParam* src, const ModConnection* tmpl)
{
    __try { vcall<void>(is, vs, src, (int64_t)0, tmpl); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehStopLearn(void* is, int vs, const ModParam* src, const ModConnection* tmpl)
{
    __try { vcall<void>(is, vs, src, tmpl); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void modFault(const char* what)
{
    g_modFaulted = true;
    CU_LOGE("modulators: %s faulted: modulator calls off until Cubase restarts", what);
}
} // namespace

bool modulationLearnAvailable()
{
    return modulatorsAvailable() && g_modLearnLayout == 1 && g_effInstanceIdFn && O("ModService.learnOn") > 0 &&
           O("ModService.learnSource") > 0 && O("ModService.learnTemplate") > 0 && O("Effect.instance") > 0;
}

bool modulatorDeviceId(void* device, int64_t* out)
{
    if (!modulationLearnAvailable() || !device || !g_effInstanceIdFn || !guard(device, "VstCtrlInternalEffect")) return false;
    void* inst = (char*)device + O("Effect.instance");
    uintptr_t vt = 0, fn = 0;
    int vs = O("Instance.vslot.id");
    if (!hooks::safeCopy(inst, &vt, sizeof vt) || !vt || !hooks::safeCopy((const void*)(vt + 8 * (size_t)vs), &fn, sizeof fn) ||
        fn != g_effInstanceIdFn)
        return false;
    bool ok = false;
    int64_t id = sehDeviceId(inst, vs, ok);
    if (!ok) { modFault("device id"); return false; }
    if (out) *out = id;
    return id != 0;
}

bool modulatorSources(void* device, std::vector<ModParam>& out)
{
    out.clear();
    int64_t id = 0;
    void* is = modService();
    if (!is || !modulatorDeviceId(device, &id)) return false;
    RawVec v{};
    if (!sehSources(is, O("ModService.vslot.sourcesOfDevice"), &v, id)) { modFault("sources of a modulator"); return false; }
    if (v.first) {
        bool sane = v.last >= v.first && v.end >= v.last && v.last - v.first <= 64;
        if (sane) out.assign(v.first, v.last);
        // Cubase's std::allocator buffer (ucrt malloc, the core is /MD on the same ucrt). A buffer of 4096 bytes or more
        // was over-allocated for alignment and keeps its real address just below (MSVC _Allocate_manually_vector_aligned).
        size_t bytes = (size_t)((char*)v.end - (char*)v.first);
        void* raw = v.first;
        if (bytes >= 4096) raw = reinterpret_cast<void**>(v.first)[-1];
        free(raw);
        if (!sane) { CU_LOGW("modulators: a modulator lists an implausible output count: ignored"); return false; }
    }
    return true;
}

bool modulatorSource(void* device, ModParam* out)
{
    std::vector<ModParam> all;
    if (!modulatorSources(device, all) || all.empty()) return false;
    if (out) *out = all[0];
    return true;
}

int modulationLearnState(ModParam* source)
{
    if (!modulationLearnAvailable()) return -1;
    void* is = modService();
    if (!is) return -1;
    int32_t on = 0;
    ModParam src{};
    if (!hooks::safeCopy((char*)is + O("ModService.learnOn"), &on, sizeof on) ||
        !hooks::safeCopy((char*)is + O("ModService.learnSource"), &src, sizeof src))
        return -1;
    if (on != 1) return 0;
    if (source) *source = src;
    return 1;
}

int modulationLearnStart(const ModParam& source)
{
    if (!modulationLearnAvailable()) return -1;
    void* is = modService();
    if (!is) return -1;
    ModConnection tmpl;
    if (!sehStartLearn(is, O("ModService.vslot.startLearn"), &source, &tmpl)) { modFault("start learn"); return -1; }
    return modulationLearnState(nullptr) == 1 ? 0 : -1;
}

int modulationLearnStop()
{
    if (!modulationLearnAvailable()) return -1;
    void* is = modService();
    if (!is) return -1;
    ModParam src{};
    if (modulationLearnState(&src) != 1) return 0;
    // stopLearn ends only the learn whose source and template ids match: hand it the running learn's own.
    ModConnection tmpl;
    if (!hooks::safeCopy((char*)is + O("ModService.learnTemplate"), &tmpl, 2 * sizeof(ModParam))) return -1;
    if (!sehStopLearn(is, O("ModService.vslot.stopLearn"), &src, &tmpl)) { modFault("stop learn"); return -1; }
    return modulationLearnState(nullptr) == 0 ? 0 : -1;
}

// ---- modulation connections (batch 3)
namespace {
struct ConnAddress { ModParam source, target; };
static_assert(sizeof(ConnAddress) == 32, "ConnectionAddress layout");
struct ConnVec { ModConnection* first; ModConnection* last; ModConnection* end; };

void releaseExtra(void* extra)
{
    if (extra) reinterpret_cast<Steinberg::FUnknown*>(extra)->release();
}

// Copies the list out and frees it as Cubase's vector would: each element's +0x38 reference, then the buffer (ucrt
// heap, shared with the /MD core; a block of 4096 bytes or more keeps its real address just below).
bool takeConnections(ConnVec& v, std::vector<ModConnRec>& out)
{
    __try {
        if (!v.first) return true;
        if (v.last < v.first || v.end < v.last || (size_t)(v.last - v.first) > 100000) return false;
        for (ModConnection* c = v.first; c != v.last; ++c) {
            out.push_back({ c->source, c->target, c->depth, c->polarity, c->active != 0 });
            releaseExtra(c->extra);
        }
        size_t bytes = (size_t)((char*)v.end - (char*)v.first);
        void* raw = v.first;
        if (bytes >= 4096) raw = reinterpret_cast<void**>(v.first)[-1];
        free(raw);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehConnList(void* is, int vs, ConnVec* out, const ModParam* src, int64_t device)
{
    __try {
        if (src) vcall<void*>(is, vs, out, src);
        else vcall<void*>(is, vs, out, device);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

int sehTryCreate(void* is, int vs, const ConnAddress* a, bool checkOnly)
{
    __try { return vcall<int32_t>(is, vs, a, checkOnly); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -100; }
}

bool sehConnAddressCall(void* is, int vs, const ConnAddress* a, int on)
{
    __try {
        if (on < 0) vcall<void>(is, vs, a);
        else vcall<void>(is, vs, a, on != 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehUpdateConnection(void* is, int vs, ModConnection* c)
{
    __try { vcall<void>(is, vs, c); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// getRootValue's first argument is not the plug-in's IEditController: it calls vslot 5 on it (setComponentState on an
// IEditController). Cubase's own callers (0x1BE8DE0, 0x1C156A0, 0x1C16580) pass the device queried for the IID at
// 0x5505F50 (helper 0x189CEC0) and release it after. 1 found, 0 not modulated / no such interface, -1 fault.
int sehRootValue(void* is, int vs, void* device, const uint8_t* iid, const ModParam* p, double* out, const double* set = nullptr)
{
    void* ifc = nullptr;
    __try {
        if (vcall<int32_t>(device, 0, iid, &ifc) != 0 || !ifc) return 0;
        int r = 1;
        if (set) vcall<void>(is, vs, ifc, p, *set, static_cast<uint8_t>(0));    // 0: he does not hold it
        else r = vcall<bool>(is, vs, ifc, p, out) ? 1 : 0;
        vcall<uint32_t>(ifc, 2);
        return r;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

// Modulators::Service::IListener (5 slots, no destructor slot; Cubase's ModulationConnectionHandler implements the
// same). Called on the UI thread with the service's mutex held: it only hands the change on, never calls Cubase.
std::atomic<void (*)()> g_modConnChanged{ nullptr };

struct ModConnListener {
    virtual void connectionsChanged() { notify(); }
    virtual void connectionUpdated(ModConnection* copy)   // a copy with a reference on +0x38 for us
    {
        if (copy) { __try { releaseExtra(copy->extra); copy->extra = nullptr; } __except (EXCEPTION_EXECUTE_HANDLER) {} }
        notify();
    }
    virtual void rootValuesChanged(const void*) {}        // a modulated parameter's own value: not a connection change
    virtual void learnResult(int64_t*, int*, bool) {}
    virtual void learnState(bool, ModParam*, ModParam*) {}
    static void notify()
    {
        try { if (auto f = g_modConnChanged.load(std::memory_order_acquire)) f(); }
        catch (...) {}   // nothing may unwind into Cubase
    }
};
ModConnListener g_modConnListener;
bool g_modConnListening = false;

bool sehListener(void* is, int vs, void* l)
{
    __try { vcall<void>(is, vs, l); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
} // namespace

int vstParamTagBase() { return O("VstParam.tagBase"); }

bool modConnectionsAvailable()
{
    return modulationLearnAvailable() && g_modConnLayout == 1 && O("VstParam.tagBase") > 0;
}

bool modConnectionsOf(const ModParam* source, int64_t targetDevice, std::vector<ModConnRec>& out)
{
    out.clear();
    void* is = modConnectionsAvailable() ? modService() : nullptr;
    if (!is) return false;
    ConnVec v{};
    int vs = source ? O("ModService.vslot.connectionsForSource") : O("ModService.vslot.connectionsForTargetDevice");
    if (!sehConnList(is, vs, &v, source, targetDevice)) { modFault("connection list"); return false; }
    if (!takeConnections(v, out)) { modFault("connection list copy"); out.clear(); return false; }
    return true;
}

int modConnect(const ModParam& source, const ModParam& target, bool checkOnly)
{
    void* is = modConnectionsAvailable() ? modService() : nullptr;
    if (!is) return -1;
    ConnAddress a{ source, target };
    int r = sehTryCreate(is, O("ModService.vslot.tryCreateConnection"), &a, checkOnly);
    if (r == -100) { modFault("create connection"); return -1; }
    return r;
}

bool modRemoveConnection(const ModParam& source, const ModParam& target)
{
    void* is = modConnectionsAvailable() ? modService() : nullptr;
    if (!is) return false;
    ConnAddress a{ source, target };
    if (!sehConnAddressCall(is, O("ModService.vslot.removeConnection"), &a, -1)) { modFault("remove connection"); return false; }
    return true;
}

bool modActivateConnection(const ModParam& source, const ModParam& target, bool on)
{
    void* is = modConnectionsAvailable() ? modService() : nullptr;
    if (!is) return false;
    ConnAddress a{ source, target };
    if (!sehConnAddressCall(is, O("ModService.vslot.activateConnection"), &a, on ? 1 : 0)) { modFault("activate connection"); return false; }
    return true;
}

bool modUpdateConnection(const ModConnRec& c)
{
    void* is = modConnectionsAvailable() ? modService() : nullptr;
    if (!is) return false;
    ModConnection conn;                 // flag30 0, extra null: what every list Cubase builds holds
    conn.source = c.source;
    conn.target = c.target;
    conn.depth = c.depth;
    conn.polarity = c.polarity;
    conn.active = c.active ? 1 : 0;
    if (!sehUpdateConnection(is, O("ModService.vslot.updateConnection"), &conn)) { modFault("update connection"); return false; }
    return true;
}

namespace {
// The IID is a constant (the interface Cubase queries a target device for). The ModRoot.iid symbol, found on every
// build, only guards it: a call runs only when the bytes at the resolved address equal this, anything else turns it off.
constexpr uint8_t kRootIid[16] = { 0x64, 0xE1, 0xBC, 0x65, 0x12, 0xFF, 0x68, 0x4B,
                                   0xBF, 0x9C, 0x98, 0x9D, 0x50, 0x1D, 0xD4, 0x6B };

void* rootService(void* device)
{
    void* is = modConnectionsAvailable() ? modService() : nullptr;
    const uint8_t* iid = reinterpret_cast<const uint8_t*>(sym::get("ModRoot.iid"));
    uint8_t seen[16] = {};
    const bool ok = is && device && iid && hooks::safeCopy(iid, seen, sizeof seen) && memcmp(seen, kRootIid, sizeof kRootIid) == 0 && isTypeOfCached(device, "PDeviceNode");
    return ok ? is : nullptr;
}
} // namespace

int modRootValue(void* device, const ModParam& p, double* out)
{
    void* is = out ? rootService(device) : nullptr;
    if (!is) return -1;
    int r = sehRootValue(is, O("ModService.vslot.getRootValue"), device, kRootIid, &p, out);
    if (r < 0) modFault("root value");
    if (r != 1) return r;
    std::vector<ModConnRec> all;        // Cubase keeps the setting of a value whose modulator is gone, as it was then
    if (!modConnectionsOf(nullptr, p.device, all)) return -1;
    return std::any_of(all.begin(), all.end(), [&](const ModConnRec& c) { return same(c.target, p); }) ? 1 : 0;
}

void modSetRootValue(void* device, const ModParam& p, double v)
{
    double now = 0;
    if (modRootValue(device, p, &now) != 1 || now == v) return;
    if (sehRootValue(modService(), O("ModService.vslot.setRootValue"), device, kRootIid, &p, nullptr, &v) < 0) modFault("set root value");
}

bool modConnListen(void (*onChange)())
{
    if (g_modConnListening) return true;
    void* is = modConnectionsAvailable() ? modService() : nullptr;
    if (!is) return false;
    g_modConnChanged.store(onChange, std::memory_order_release);
    if (!sehListener(is, O("ModService.vslot.addListener"), &g_modConnListener)) { modFault("add listener"); return false; }
    g_modConnListening = true;
    CU_LOGI("modulation connections: listening to Cubase's changes");
    return true;
}

void modConnUnlisten()
{
    if (!g_modConnListening) return;
    g_modConnListening = false;
    g_modConnChanged.store(nullptr, std::memory_order_release);
    // Not through modService(): the listener must come off even after a fault turned the modulator calls off.
    void* is = sehModService(sym::fn<ModServiceFn>("Modulators::iservice"));
    uintptr_t vt = 0;
    if (!is || !hooks::safeCopy(is, &vt, sizeof vt) || vt != g_modServiceVt ||
        !sehListener(is, O("ModService.vslot.removeListener"), &g_modConnListener)) {
        CU_LOGE("modulation connections: the listener could not be removed; it stays (it only reads an atomic)");
        return;
    }
    CU_LOGI("modulation connections: listener removed");
}

void* modulatorsOpenWindow(void* root, void* trackEvent)
{
    if (!modulatorsAvailable() || !root || !trackEvent || root != activeRoot() || !guard(trackEvent, "MTrackEvent")) return nullptr;
    int fault = 0;
    void* w = sehOpenBreakout(sym::fn<CtxCtorFn>("ModulatorsUIContext::ctor"), sym::fn<CtxDtorFn>("ModulatorsUIContext::dtor"),
                              sym::fn<OpenBreakoutFn>("Modulators::openBreakout"), g_modContextVt, root, trackEvent, fault);
    if (fault) {
        g_modFaulted = true;
        CU_LOGE("modulators: opening the Modulators window failed (%s): modulator calls off until Cubase restarts",
                fault == -1 ? "context faulted" : fault == -3 ? "context has another vtable" : "open / context end faulted");
    }
    return w;
}

// ---- Cubase's Modulators panel of one track, as a view the core hosts (topbar.cpp) ----
namespace {
using BreakoutCtorFn = void* (__fastcall*)(void*, void*);
using OpNewFn = void* (__fastcall*)(size_t);
using WeakRefFn = void* (__fastcall*)(void*);

// The panel's controller is a ModulatorsBreakoutWindowController (a private context pinned to the track, as Cubase's own
// Modulators window has) that answers as the Lower Zone's does: isInLowerzone (the horizontal card list), the
// toolbar's open-in-window and the key commands (Open Modulators in Window). Its vtable is a copy of the breakout's with
// those three slots taken from ModulatorsLowerzoneController's; [0] is the complete object locator, so RTTI still names the breakout class. Built once
// after modPanelAvailable's checks; never freed (a controller Cubase ends after the core let go may still point here).
constexpr int kPanelVtMax = 64;
uintptr_t g_panelVt[1 + kPanelVtMax] = {};
int g_panelVtState = -1;   // -1 not checked, 0 refused for the session, 1 built

// Cubase finds its open Modulators windows by asking each window's controller isTypeOf
// ("ModulatorsBreakoutWindowController"): open-in-window brings the track's open one to front (0x1BE1140, 0x1C00790), the
// window layout stores it as a Modulators window (0x1BE05F0 / 0x1BE0670). The panel is none of them: its controller answers
// no to that one name (else the panel's own open-in-window "brought the panel to front" and opened nothing), the rest
// goes to the breakout's isTypeOf.
using CtrlIsTypeOfFn = bool (__fastcall*)(void*, const char*, bool);
CtrlIsTypeOfFn g_breakoutIsTypeOf = nullptr;

bool __fastcall panelIsTypeOf(void* self, const char* cls, bool askBase)
{
    if (cls && !strcmp(cls, "ModulatorsBreakoutWindowController")) return false;
    return g_breakoutIsTypeOf(self, cls, askBase);
}

uintptr_t vtSlot(uintptr_t vt, int k)
{
    uintptr_t fn = 0;
    return hooks::safeCopy((const void*)(vt + 8 * (size_t)k), &fn, sizeof fn) ? fn : 0;
}

bool codeIs(uintptr_t fn, const uint8_t* bytes, size_t n)
{
    uint8_t code[8] = {};
    return fn && n <= sizeof code && hooks::safeCopy((const void*)fn, code, n) && memcmp(code, bytes, n) == 0;
}

// The Lower Zone controller's open-in-window (vslot 25, 0x1BFBD30 on 16.0.5): mov rcx,[rcx+context] / test rcx,rcx /
// jne openBreakout / ret. Checked by its code and jump target, not by a signature: the same 17 bytes open another
// function (0x2BC1140, a jump elsewhere), so a byte pattern alone matches twice.
bool isLowerzoneOpenInWindow(uintptr_t fn)
{
    uint8_t c[17] = {};
    if (!fn || !hooks::safeCopy((const void*)fn, c, sizeof c)) return false;
    static const uint8_t kHead[] = { 0x48, 0x8B, 0x89 }, kMid[] = { 0x48, 0x85, 0xC9, 0x0F, 0x85 };
    int32_t disp = 0, rel = 0;
    memcpy(&disp, c + 3, 4);
    memcpy(&rel, c + 12, 4);
    uintptr_t target = fn + 16 + (intptr_t)rel;
    return memcmp(c, kHead, 3) == 0 && disp == O("ModulatorsCtrl.context") && memcmp(c + 7, kMid, 5) == 0 && c[16] == 0xC3 &&
           target == sym::get("Modulators::openBreakout");
}

// The Lower Zone controller's command handler (vslot 27, 0x1BFB570 on 16.0.5): it opens nothing without a context
// (cmp qword [rcx+context],0 after its prologue) and answers "Modulators / Open Modulators in Window" (the breakout's
// answers "... in Lower Zone"); the panel takes it so Cubase's key commands do what they do in the Lower Zone.
bool isLowerzoneOnCommand(uintptr_t fn)
{
    uint8_t c[19] = {};
    if (!fn || !hooks::safeCopy((const void*)fn, c, sizeof c)) return false;
    static const uint8_t kHead[] = { 0x40, 0x56, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x83, 0xB9 };
    int32_t disp = 0;
    memcpy(&disp, c + 14, 4);
    return memcmp(c, kHead, sizeof kHead) == 0 && disp == O("ModulatorsCtrl.context") && c[18] == 0x00;
}

// "" when the controllers are the ones the panel was made for, else why not.
std::string checkPanelControllers()
{
    if (g_modPanelLayout != 1 || !g_breakoutCtrlVt || !g_lowerzoneCtrlVt) return "controller vtables not found or failed the slot check";
    const int slots = O("ModulatorsCtrl.vtSlots"), sOpen = O("ModulatorsCtrl.vslot.openInOtherPlace");
    const int sLz = O("ModulatorsCtrl.vslot.isInLowerzone"), sCmd = O("ModulatorsCtrl.vslot.onCommand");
    if (slots <= 0 || slots > kPanelVtMax || sOpen < 0 || sOpen >= slots || sLz < 0 || sLz >= slots || sCmd < 0 || sCmd >= slots)
        return "offsets missing";
    if (hooks::vtableSlots(g_breakoutCtrlVt) != (size_t)slots || hooks::vtableSlots(g_lowerzoneCtrlVt) != (size_t)slots)
        return "controller vtables are not " + std::to_string(slots) + " slots";
    uintptr_t bOpen = sym::get("ModulatorsBreakoutWindowController::openInLowerzone");
    if (!bOpen || vtSlot(g_breakoutCtrlVt, sOpen) != bOpen || !isLowerzoneOpenInWindow(vtSlot(g_lowerzoneCtrlVt, sOpen)))
        return "the open-in-window slots are not the verified functions";
    static const uint8_t kRetFalse[] = { 0x32, 0xC0, 0xC3 }, kRetTrue[] = { 0xB0, 0x01, 0xC3 };   // xor al,al / mov al,1; ret
    if (!codeIs(vtSlot(g_breakoutCtrlVt, sLz), kRetFalse, 3) || !codeIs(vtSlot(g_lowerzoneCtrlVt, sLz), kRetTrue, 3))
        return "isInLowerzone is not false / true in the two controllers";
    if (!isLowerzoneOnCommand(vtSlot(g_lowerzoneCtrlVt, sCmd))) return "the Lower Zone's command handler is not the verified function";
    const int sType = O("FObject.vslot.isTypeOf");
    if (sType <= 0 || sType >= slots || sType == sOpen || sType == sLz || sType == sCmd || !hooks::isCodeAddr(vtSlot(g_breakoutCtrlVt, sType)))
        return "the breakout's isTypeOf slot is not a function";
    if (!sym::get("ModulatorsBreakoutWindowController::ctor") || !sym::get("Cubase::operatorNew") ||
        !sym::get("WeakAddressRef::get") || !sym::get("ModulatorsBreakoutWindowController::closeWindow"))
        return "symbols unresolved";
    if (O("ModulatorsCtrl.size") != 0x1B8 || O("ModulatorsCtrl.context") <= 0 || O("ModulatorsCtrl.windowRef") <= 0 ||
        O("ModulatorsCtrl.icontroller") <= 0 || O("UWindow.weakSubobj") <= 0 || O("IController.vslot.lookupValue") <= 0)
        return "offsets missing";
    return {};
}

// -1 faulted building the context, -2 faulted later, -3 context of another class.
void* sehMakePanelCtrl(CtxCtorFn ctor, CtxDtorFn dtor, BreakoutCtorFn bctor, OpNewFn opNew, uintptr_t ctxVt, void* root,
                       void* trackEvent, size_t size, int keepOff, int trackOff, int& fault)
{
    alignas(16) unsigned char ctx[0x80] = {};
    fault = 0;
    __try { ctor(ctx, root); }
    __except (EXCEPTION_EXECUTE_HANDLER) { fault = -1; return nullptr; }
    if (*reinterpret_cast<uintptr_t*>(ctx) != ctxVt) { fault = -3; return nullptr; }
    void* ctrl = nullptr;
    __try {
        *reinterpret_cast<bool*>(ctx + keepOff) = true;
        *reinterpret_cast<void**>(ctx + trackOff) = trackEvent;
        void* mem = opNew(size);
        ctrl = mem ? bctor(mem, ctx) : nullptr;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { fault = -2; ctrl = nullptr; }
    __try { dtor(ctx); }
    __except (EXCEPTION_EXECUTE_HANDLER) { fault = -2; }
    return ctrl;
}

void* sehPanelCreateView(void* ictrl)
{
    __try { return skinCreateView("ModulatorsTabZoneView", ictrl); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

void* sehPanelLookupValue(void* ictrl, int slot, const char* name)
{
    __try { return vcall<void*>(ictrl, slot, name); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool sehPanelRelease(void* obj)
{
    __try { vcall<uint32_t>(obj, 2); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void* sehWeakRef(WeakRefFn fn, void* addr)
{
    __try { return fn(addr); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

int32_t refCountOf(void* obj)
{
    int32_t n = 0;
    return hooks::safeCopy((char*)obj + 8, &n, sizeof n) ? n : -1;   // FObject's reference count
}
} // namespace

bool modPanelAvailable()
{
    if (g_panelVtState == 0 || !modulatorsAvailable()) return false;
    if (g_panelVtState == 1) return true;
    std::string why = checkPanelControllers();
    const int slots = O("ModulatorsCtrl.vtSlots");
    if (why.empty() && !hooks::safeCopy((const void*)(g_breakoutCtrlVt - 8), g_panelVt, 8 * (size_t)(1 + slots)))
        why = "the breakout vtable could not be read";
    if (!why.empty()) {
        g_panelVtState = 0;
        CU_LOGW("modulators panel: unavailable this session: %s", why.c_str());
        return false;
    }
    for (int k : { O("ModulatorsCtrl.vslot.openInOtherPlace"), O("ModulatorsCtrl.vslot.isInLowerzone"),
                   O("ModulatorsCtrl.vslot.onCommand") })
        g_panelVt[1 + k] = vtSlot(g_lowerzoneCtrlVt, k);
    const int sType = O("FObject.vslot.isTypeOf");
    g_breakoutIsTypeOf = (CtrlIsTypeOfFn)g_panelVt[1 + sType];
    g_panelVt[1 + sType] = (uintptr_t)&panelIsTypeOf;
    g_panelVtState = 1;
    CU_LOGI("modulators panel: controller checked (breakout vtable %p, Lower Zone list, open-in-window and commands from %p, "
            "not a Modulators window to Cubase)", (void*)g_breakoutCtrlVt, (void*)g_lowerzoneCtrlVt);
    return true;
}

void* modulatorsPanelCreate(void* root, void* trackEvent, void** ctrlOut)
{
    if (ctrlOut) *ctrlOut = nullptr;
    if (!modPanelAvailable() || !root || !trackEvent || root != activeRoot() || !guard(trackEvent, "MTrackEvent")) return nullptr;
    int fault = 0;
    void* ctrl = sehMakePanelCtrl(sym::fn<CtxCtorFn>("ModulatorsUIContext::ctor"), sym::fn<CtxDtorFn>("ModulatorsUIContext::dtor"),
                                  sym::fn<BreakoutCtorFn>("ModulatorsBreakoutWindowController::ctor"),
                                  sym::fn<OpNewFn>("Cubase::operatorNew"), g_modContextVt, root, trackEvent,
                                  (size_t)O("ModulatorsCtrl.size"), O("ModulatorsUIContext.keepTrack"),
                                  O("ModulatorsUIContext.track"), fault);
    if (fault) {
        g_modFaulted = true;
        CU_LOGE("modulators panel: making the controller failed (%s): modulator calls off until Cubase restarts",
                fault == -1 ? "context faulted" : fault == -3 ? "context has another vtable" : "controller / context end faulted");
        return nullptr;
    }
    if (!ctrl) { CU_LOGE("modulators panel: no controller made for track %p", trackEvent); return nullptr; }
    uintptr_t vt = 0;
    if (!hooks::safeCopy(ctrl, &vt, sizeof vt) || vt != g_breakoutCtrlVt) {
        // Not the object the checks were made for: nothing of it is called, not even its release (left to leak).
        g_panelVtState = 0;
        CU_LOGE("modulators panel: controller %p has vtable %p, not the breakout's %p: panels off this session", ctrl, (void*)vt,
                (void*)g_breakoutCtrlVt);
        return nullptr;
    }
    *reinterpret_cast<uintptr_t*>(ctrl) = (uintptr_t)&g_panelVt[1];
    void* ictrl = (char*)ctrl + O("ModulatorsCtrl.icontroller");
    // What init (0x1BFAE10) set from the breakout's isInLowerzone, set again for the Lower Zone's: the toolbar's switch
    // offers the window, not the Lower Zone.
    void* supports = sehPanelLookupValue(ictrl, O("IController.vslot.lookupValue"), "supportsOpenInLowerzone");
    if (!supports || !valueSetInt(supports, 0)) CU_LOGW("modulators panel: supportsOpenInLowerzone could not be reset");
    void* view = sehPanelCreateView(ictrl);
    int32_t refs = refCountOf(ctrl);
    if (!view) {
        modulatorsPanelRestore(ctrl);
        sehPanelRelease(ctrl);
        CU_LOGE("modulators panel: ModulatorsTabZoneView could not be made for track %p", trackEvent);
        return nullptr;
    }
    // The view holds the controller as Cubase's breakout window's does (0x1C003A0 releases its own after createView);
    // if it did not, ours stays for the view's life (a leak, never a dangling controller).
    if (refs >= 2) sehPanelRelease(ctrl);
    else CU_LOGW("modulators panel: the view holds no controller reference (%d): the controller is kept", refs);
    if (ctrlOut) *ctrlOut = ctrl;
    return view;
}

void modulatorsPanelRestore(void* ctrl)
{
    uintptr_t vt = 0;
    if (ctrl && hooks::safeCopy(ctrl, &vt, sizeof vt) && vt == (uintptr_t)&g_panelVt[1])
        *reinterpret_cast<uintptr_t*>(ctrl) = g_breakoutCtrlVt;
}

void* modulatorsPanelTrack(void* ctrl, bool* keep)
{
    void* ctx = nullptr;
    void* track = nullptr;
    bool k = false;
    uintptr_t vt = 0;
    if (keep) *keep = false;
    if (!ctrl || !hooks::safeCopy((char*)ctrl + O("ModulatorsCtrl.context"), &ctx, sizeof ctx) || !ctx) return nullptr;
    if (!hooks::safeCopy(ctx, &vt, sizeof vt) || vt != g_modContextVt) return nullptr;
    hooks::safeCopy((char*)ctx + O("ModulatorsUIContext.track"), &track, sizeof track);
    hooks::safeCopy((char*)ctx + O("ModulatorsUIContext.keepTrack"), &k, sizeof k);
    if (keep) *keep = k;
    return track;
}

bool modulatorsPanelBindWindow(void* ctrl, void* uwindow)
{
    auto weak = sym::fn<WeakRefFn>("WeakAddressRef::get");
    const int refOff = O("ModulatorsCtrl.windowRef");
    if (!ctrl || !uwindow || !weak || refOff <= 0) return false;
    void* old = nullptr;
    if (!hooks::safeCopy((char*)ctrl + refOff, &old, sizeof old) || old) return false;
    void* r = sehWeakRef(weak, (char*)uwindow + O("UWindow.weakSubobj"));
    if (!r) return false;
    *reinterpret_cast<void**>((char*)ctrl + refOff) = r;   // released by the controller's destructor (0x1BE0E20)
    return true;
}

bool inspectorAvailable()
{
    if (!sym::trusted() || !verifyLayout() || g_inspectorLayout != 1) return false;
    for (uintptr_t v : g_inspectorVt) if (!v) return false;
    int a, b, c, d, e, f;
    return sym::get("CustomSettings::ModelCache::instance") && sym::get("UPlugView::create") &&
           inspectorOffsets(a, b, c, d, e, f);
}

int inspectorItemCondition(const char* focusId, const std::string& condition, bool set)
{
    if (!focusId || !inspectorAvailable()) return -1;
    int mapOff, pathSlot, rootSlot, findSlot, condSlot, setSlot;
    inspectorOffsets(mapOff, pathSlot, rootSlot, findSlot, condSlot, setSlot);
    void* cache = callModelCache(sym::fn<ModelCacheFn>("CustomSettings::ModelCache::instance"));
    if (!cache) return -1;
    void* model = findInspectorModel(cache, mapOff, pathSlot);
    if (!model) return 0;                                  // the Inspector's model is not there (yet)
    void* root = modelRoot(model, rootSlot);            // add-ref'd
    if (!root) return 0;
    int r = 0;
    uintptr_t vt = 0;
    if (hooks::safeCopy(root, &vt, sizeof vt) && vt == g_inspectorVt[kVtItem]) {
        FocusIdFilter f{ g_inspectorVt[kVtFilter], focusId };
        if (void* item = findChildItem(root, findSlot, &f)) {
            int c = itemCondition(item, condSlot, setSlot, &condition, set);
            r = c < 0 ? -1 : (c == 1 || set) ? 1 : 0;
        }
    }
    releaseVb(root);
    return r;
}

namespace {
// The Left Zone's tab model (CustomSettingsProjectPageLeftZone, focus path project:leftzone).
const char* const kLeftZoneModelPath[] = { "project", "leftzone" };

bool removeChildItem(void* parent, int slot, void* child)
{
    if (*(uintptr_t*)parent != g_inspectorVt[kVtItem] || *(uintptr_t*)child != g_inspectorVt[kVtItem]) return false;
    vcall<void>(parent, slot, child);
    return true;
}
} // namespace

int dropLeftZoneItem(const char* focusId)
{
    if (!focusId || !inspectorAvailable()) return -1;
    int mapOff, pathSlot, rootSlot, findSlot, condSlot, setSlot;
    inspectorOffsets(mapOff, pathSlot, rootSlot, findSlot, condSlot, setSlot);
    int removeSlot = O("CustomSettings.Item.vslot.removeChild");
    if (removeSlot <= 0) return -1;
    void* cache = callModelCache(sym::fn<ModelCacheFn>("CustomSettings::ModelCache::instance"));
    if (!cache) return -1;
    void* models[8]{};
    int n = findModels(cache, mapOff, pathSlot, kLeftZoneModelPath, std::size(kLeftZoneModelPath), models, 8);
    int dropped = 0;
    for (int i = 0; i < n; ++i) {
        void* root = modelRoot(models[i], rootSlot);    // add-ref'd
        if (!root) continue;
        FocusIdFilter f{ g_inspectorVt[kVtFilter], focusId };
        if (void* item = findChildItem(root, findSlot, &f))
            if (removeChildItem(root, removeSlot, item)) ++dropped;
        releaseVb(root);
    }
    return dropped;
}

namespace {
// FUnknown::queryInterface (slot 0) / release (slot 2).
void* queryUnknown(void* unk, const void* iid)
{
    void* out = nullptr;
    int32_t r = vcall<int32_t>(unk, 0, iid, &out);
    return r == 0 ? out : nullptr;
}

uint32_t releaseUnk(void* unk)
{
    return vcall<uint32_t>(unk, 2);
}

void addRefUnk(void* unk)
{
    vcall<uint32_t>(unk, 1);
}

void* subController(void* ic, int slot, const char* name)
{
    return vcall<void*>(ic, slot, name);
}

int checkConditionOf(void* ic, int slot, const char* name)
{
    return vcall<bool>(ic, slot, name) ? 1 : 0;
}

void* lookupValueOf(void* ic, int slot, const char* name)
{
    return vcall<void*>(ic, slot, name);
}
} // namespace

void* contextController(void* context)
{
    if (!context || !inspectorAvailable()) return nullptr;
    // IController's IID {61E8B7A2-C001-4A7E-8274-058E930171CD}, as Cubase stores it: a value, not an address in Cubase.
    static const uint8_t kIControllerIid[16] = { 0xA2, 0xB7, 0xE8, 0x61, 0x01, 0xC0, 0x7E, 0x4A,
                                                 0x82, 0x74, 0x05, 0x8E, 0x93, 0x01, 0x71, 0xCD };
    void* ic = queryUnknown(context, kIControllerIid);
    if (!ic) return nullptr;
    // Only the Inspector's controller is used this way: its IController sub-object's vtable.
    uintptr_t vt = 0;
    if (!hooks::safeCopy(ic, &vt, sizeof vt) || vt != g_inspectorVt[kVtController]) { releaseUnk(ic); return nullptr; }
    return ic;
}

uint32_t releaseUnknown(void* unk)
{
    return unk ? releaseUnk(unk) : 0;
}

void addRefUnknown(void* unk)
{
    if (unk) addRefUnk(unk);
}


namespace {
using RebuildFn = void(__fastcall*)(void* inspectorController);
bool callRebuild(RebuildFn f, void* ctrl)
{
    f(ctrl);
    return true;
}
} // namespace

bool rebuildInspector(void* inspectorController)
{
    if (!inspectorController || !inspectorAvailable()) return false;
    auto f = sym::fn<RebuildFn>("TrackInspectorController::rebuild");
    int sub = O("TrackInspectorController.iController");
    uintptr_t vt = 0;
    if (!f || sub <= 0 || !hooks::safeCopy(inspectorController, &vt, sizeof vt) || vt != g_inspectorVt[kVtController])
        return false;
    return callRebuild(f, (char*)inspectorController - sub);
}

bool inspectorTrack(void* inspectorController, const char* const* typeNames, size_t typeCount, int* typeIndex,
                    std::string* name)
{
    if (typeIndex) *typeIndex = -1;
    if (name) name->clear();
    if (!inspectorController || !inspectorAvailable()) return false;
    int subSlot = O("IController.vslot.getSubController"), condSlot = O("IController.vslot.checkCondition");
    int lookSlot = O("IController.vslot.lookupValue");
    if (subSlot <= 0 || condSlot <= 0 || lookSlot <= 0) return false;
    void* track = subController(inspectorController, subSlot, "trackController");   // borrowed
    if (!track) return false;
    if (typeIndex) {
        for (size_t i = 0; i < typeCount; ++i) {
            std::string c = std::string("trackType:") + typeNames[i];
            if (checkConditionOf(track, condSlot, c.c_str()) == 1) { *typeIndex = (int)i; break; }
        }
    }
    if (name) {
        if (void* v = lookupValueOf(track, lookSlot, "name")) *name = valueToString(v);
    }
    return true;
}

ZoneFit fitSectionView(void* canvasIPlugView, void* canvasFrame, ZoneViewFit* out)
{
    void* upv = findUPlugView(canvasIPlugView, canvasFrame);
    if (!upv) return ZoneFit::NotZone;
    const ZoneFitOffsets& o = zoneFitOffsets();
    if (!o.ok) return ZoneFit::NotZone;
    void* body = nullptr;
    if (!readPtr((char*)upv + o.parent, &body) || !body || !guard(body, "UView")) return ZoneFit::NotZone;
    uint32_t flags = 0;
    if (!hooks::safeCopy((char*)upv + o.flags, &flags, sizeof flags) || !(flags & o.attached))
        return ZoneFit::Pending;
    ZoneViewFit f;
    if (!readNodeFrame(body, o, f.wrapper) || !readNodeFrame(upv, o, f.uplug)) return ZoneFit::Pending;
    memcpy(f.container, f.wrapper, sizeof f.container);
    if (out) *out = f;
    int32_t want[4] = { 0, 0, f.wrapper[2] - f.wrapper[0], f.wrapper[3] - f.wrapper[1] };
    if (want[2] <= 0 || want[3] <= 0) return ZoneFit::Pending;
    // From now on the canvas follows the body (UView::setSizeFlags: resizable both ways), set only after attach so
    // the attach-time size request matched the canvas's own size (Canvas::setInitialSize).
    if ((flags & 0xF00) != 0xF00) {
        flags = (flags & 0xFFFFF0FF) | 0xF00;
        hooks::safeCopy(&flags, (char*)upv + o.flags, sizeof flags) ;
    }
    if (sameRect(f.uplug, want)) return ZoneFit::Settled;
    auto fn = sym::fn<SetFrameFn>("UView::setFrame");
    if (!fn) return ZoneFit::NotZone;
    fn(upv, want, true);                 // no inner handler (this block's rule): the caller's callCore judges a fault
    return ZoneFit::Fitted;
}

namespace {
using CreatePlugViewFn = void* (__fastcall*)(void* iplugview, double scale);
using InsertViewFn = bool (__fastcall*)(void* parent, int index, void* child);

int sehViewRefs(void* v, int off)
{
    __try { return *(int32_t*)((char*)v + off); } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

bool refView(void* v, bool add)
{
    vcall<uint32_t>(v, add ? 1 : 2);
    return true;
}

// UPlugView::create adopts the canvas's reference on success; insertView adopts the UPlugView's (settings.cpp).
void* hostCanvasIn(CreatePlugViewFn create, InsertViewFn insert, SetFrameFn setFrame, void* host, void* canvas,
                    const ZoneFitOffsets* o, bool* adopted)
{
    *adopted = false;
    void* upv = create(canvas, 1.0);
    if (!upv) return nullptr;
    *adopted = true;
    int32_t fr[4]{};
    void* node = *(void**)((char*)host + o->node);
    memcpy(fr, (char*)node + o->frame, sizeof fr);
    void* hnode = node;
    size_t count = *(size_t*)((char*)hnode + O("UINode.children") + 8) / sizeof(void*);
    if (!insert(host, (int)count, upv)) { vcall<uint32_t>(upv, 2); return nullptr; }
    int32_t fill[4] = { 0, 0, fr[2] - fr[0], fr[3] - fr[1] };
    setFrame(upv, fill, true);
    uint32_t& flags = *(uint32_t*)((char*)upv + o->flags);
    flags = (flags & 0xFFFFF0FF) | 0xF00;               // follows the body from now on
    return upv;
}
} // namespace

void* onlyChildView(void* uview)
{
    if (!uview || !sym::trusted()) return nullptr;
    int nodeOff = O("UView.node"), chOff = O("UINode.children"), ownerOff = O("UINode.owner");
    if (nodeOff <= 0 || chOff <= 0 || ownerOff <= 0) return nullptr;
    void* node = nullptr;
    void** data = nullptr;
    size_t bytes = 0;
    if (!readPtr((char*)uview + nodeOff, &node) || !node) return nullptr;
    if (!readPtr((char*)node + chOff, (void**)&data) || !data) return nullptr;
    if (!hooks::safeCopy((char*)node + chOff + 8, &bytes, sizeof bytes) || bytes != sizeof(void*)) return nullptr;
    void* childNode = nullptr;
    void* owner = nullptr;
    if (!readPtr(data, &childNode) || !childNode || !readPtr((char*)childNode + ownerOff, &owner) || !owner) return nullptr;
    return guard(owner, "UView") ? owner : nullptr;
}

int viewState(void* uview, bool* attached)
{
    if (attached) *attached = false;
    const ZoneFitOffsets& o = zoneFitOffsets();
    int refOff = O("FObject.refCount");
    if (!uview || !o.ok || refOff <= 0) return -1;
    uint32_t flags = 0;
    if (!hooks::safeCopy((char*)uview + o.flags, &flags, sizeof flags)) return -1;
    if (attached) *attached = (flags & o.attached) != 0;
    return sehViewRefs(uview, refOff);
}

bool viewRef(void* uview, bool add)
{
    return uview && refView(uview, add);
}

void* hostCanvas(void* hostView, void* canvasIPlugView, bool* canvasAdopted)
{
    if (canvasAdopted) *canvasAdopted = false;
    if (!hostView || !canvasIPlugView || !inspectorAvailable()) return nullptr;
    auto create = sym::fn<CreatePlugViewFn>("UPlugView::create");
    auto insert = sym::fn<InsertViewFn>("UView::insertView");
    auto setFrame = sym::fn<SetFrameFn>("UView::setFrame");
    const ZoneFitOffsets& o = zoneFitOffsets();
    if (!create || !insert || !setFrame || !o.ok || O("UINode.children") <= 0 || !guard(hostView, "UView")) return nullptr;
    bool adopted = false;
    void* upv = hostCanvasIn(create, insert, setFrame, hostView, canvasIPlugView, &o, &adopted);
    if (canvasAdopted) *canvasAdopted = adopted;
    return upv;
}

void* sectionBody(void* canvasIPlugView, void* canvasFrame)
{
    void* upv = findUPlugView(canvasIPlugView, canvasFrame);
    if (!upv) return nullptr;
    const ZoneFitOffsets& o = zoneFitOffsets();
    void* body = nullptr;
    if (!o.ok || !readPtr((char*)upv + o.parent, &body) || !body || !guard(body, "UView")) return nullptr;
    return body;
}

std::string viewChain(void* uview, int maxHops)
{
    std::string out;
    const ZoneFitOffsets& o = zoneFitOffsets();
    if (!o.ok) return out;
    void* cur = uview;
    for (int i = 0; i < maxHops && cur; ++i) {
        int32_t fr[4]{};
        readNodeFrame(cur, o, fr);
        std::string n = hooks::rttiNameOf(cur);
        if (n.rfind(".?AV", 0) == 0) n = n.substr(4);
        if (n.size() > 2 && n.compare(n.size() - 2, 2, "@@") == 0) n.resize(n.size() - 2);
        uint32_t flags = 0;
        hooks::safeCopy((char*)cur + o.flags, &flags, sizeof flags);
        int32_t fr2[4]{};
        SizeConstraints sc{};
        readViewMetrics(cur, fr2, sc);
        char buf[220];
        snprintf(buf, sizeof buf, "%s%s [%d,%d %dx%d f%03x h%g/%g/%g]", i ? " < " : "", n.c_str(), fr[0], fr[1],
                 fr[2] - fr[0], fr[3] - fr[1], (flags >> 8) & 0xFFF, sc.sizeH, sc.minH, sc.maxH);
        out += buf;
        void* par = nullptr;
        if (!readPtr((char*)cur + o.parent, &par)) break;
        cur = par;
    }
    return out;
}

// ---- guarded helpers shared with cubays.exp.plugins / cubays.exp.mixer_history ----
namespace {
uint64_t sehReadInstanceId(void* inst, int slot, bool& ok)
{
    ok = false;
    __try {
        uint64_t id = vcall<uint64_t>(inst, slot);
        ok = true;
        return id;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
} // namespace

bool deviceInstanceId(void* device, uint64_t* out)
{
    if (out) *out = 0;
    if (!device || !sym::trusted()) return false;
    int off = O("Effect.instance");
    int vs = O("Instance.vslot.id");
    if (off <= 0 || vs < 0) return false;
    void* inst = (char*)device + off;
    uintptr_t vt = 0, fn = 0;
    if (!hooks::safeCopy(inst, &vt, sizeof vt) || !vt ||
        !hooks::safeCopy((const void*)(vt + 8 * (size_t)vs), &fn, sizeof fn) ||
        !hooks::isCodeAddr(fn))
        return false;
    bool ok = false;
    uint64_t id = sehReadInstanceId(inst, vs, ok);
    if (!ok || !id) return false;
    if (out) *out = id;
    return true;
}

void* effectComponent(void* effect)
{
    if (!effect || !sym::trusted() || !isTypeOfCached(effect, "VstCtrlInternalEffect")) return nullptr;
    int compHostOff = O("Effect.compHost");
    int ifaceOff = O("VstEditController.controller");
    if (compHostOff <= 0 || ifaceOff < 0) return nullptr;
    void* host = nullptr;
    if (!hooks::safeCopy((const char*)effect + compHostOff, &host, sizeof host) || !host) return nullptr;
    void* comp = nullptr;
    if (!hooks::safeCopy((const char*)host + ifaceOff, &comp, sizeof comp) || !comp) return nullptr;
    void* vt = nullptr;
    if (!hooks::safeCopy(comp, &vt, sizeof vt) || !vt) return nullptr;
    return comp;
}

bool safeEffectInterfaces(void* effect, void** compOut, void** ctrlOut)
{
    if (compOut) *compOut = nullptr;
    if (ctrlOut) *ctrlOut = nullptr;
    if (!effect || !sym::trusted() || !isTypeOfCached(effect, "VstCtrlInternalEffect")) return false;
    int compHostOff = O("Effect.compHost");
    int ctrlHostOff = O("Effect.editControllerHost");
    int ifaceOff = O("VstEditController.controller");
    if (compHostOff <= 0 || ctrlHostOff <= 0 || ifaceOff < 0) return false;

    void* compHost = nullptr;
    void* ctrlHost = nullptr;
    if (!hooks::safeCopy((const char*)effect + compHostOff, &compHost, sizeof compHost) || !compHost) return false;
    if (!hooks::safeCopy((const char*)effect + ctrlHostOff, &ctrlHost, sizeof ctrlHost)) return false;

    void* comp = nullptr;
    void* compVt = nullptr;
    if (!hooks::safeCopy((const char*)compHost + ifaceOff, &comp, sizeof comp) || !comp) return false;
    if (!hooks::safeCopy(comp, &compVt, sizeof compVt) || !compVt) return false;

    void* ctrl = nullptr;
    if (ctrlHost) {
        void* ctrlVt = nullptr;
        if (hooks::safeCopy((const char*)ctrlHost + ifaceOff, &ctrl, sizeof ctrl) && ctrl) {
            if (!hooks::safeCopy(ctrl, &ctrlVt, sizeof ctrlVt) || !ctrlVt) ctrl = nullptr;
        }
    }
    if (compOut) *compOut = comp;
    if (ctrlOut) *ctrlOut = ctrl;
    return true;
}

bool safeReadFString(const void* fstr, std::wstring& out, uint32_t maxChars)
{
    out.clear();
    if (!fstr || !sym::trusted()) return false;
    int bufOff = O("FString.buffer");
    int flagsOff = O("FString.flags");
    if (bufOff < 0 || flagsOff < 0) return false;
    const void* buf = nullptr;
    uint32_t flags = 0;
    if (!hooks::safeCopy((const char*)fstr + bufOff, &buf, sizeof buf)) return false;
    if (!hooks::safeCopy((const char*)fstr + flagsOff, &flags, sizeof flags)) return false;
    uint32_t len = flags & 0x3FFFFFFFu;
    if (!buf || len == 0) return true;
    if (len > maxChars) return false;
    if (flags & 0x40000000u) {
        out.resize(len);
        if (!hooks::safeCopy(buf, out.data(), (size_t)len * sizeof(wchar_t))) { out.clear(); return false; }
    } else {
        std::string bytes(len, '\0');
        if (!hooks::safeCopy(buf, bytes.data(), len)) return false;
        int n = MultiByteToWideChar(CP_ACP, 0, bytes.data(), (int)len, nullptr, 0);
        out.resize(n > 0 ? n : 0);
        if (n > 0) MultiByteToWideChar(CP_ACP, 0, bytes.data(), (int)len, out.data(), n);
    }
    return true;
}

} // namespace cucu::cb
