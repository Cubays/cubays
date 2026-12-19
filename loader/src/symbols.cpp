#include <windows.h>
#include <fstream>
#include <map>
#include <sstream>
#include "hooks.h"
#include "json.h"
#include "log.h"
#include "symbols.h"
#include "symbols_logic.h"

namespace cucu::sym {

namespace {

using logic::Kind;
using logic::Def;
using logic::Map;

// ---------------------------------------------------------------------------
// Built-in map: Cubase Pro 16.0.10 (Cubase 16.exe, file version 16.0.10.208).
// Reverse-engineered with RTTI/.pdata/xref analysis; every signature was
// verified unique in .text of that build. Cubays trusts this one build: on any
// other (16.0.5 included) offsets stay untrusted and the core stays inactive (no hook, no mod, no settings page).
// ---------------------------------------------------------------------------
Map builtin16_0_10()
{
    Map m;
    m.build = "16.0.10.208";
    auto F = [&](const char* n, uint32_t rva, const char* sig, int adj = 0) {
        m.symbols[n] = Def{ rva, sig, adj, Kind::Func };
    };
    auto C = [&](const char* n, uint32_t rva, const char* sig, int adj) {
        m.symbols[n] = Def{ rva, sig, adj, Kind::Call };
    };
    auto G = [&](const char* n, uint32_t rva, const char* sig, int adj, int dispAt, int len) {
        m.symbols[n] = Def{ rva, sig, adj, Kind::Global, dispAt, len };
    };

    // --- skin engine (UIWizard / UIDescription) ---
    F("UIWizard::instance",        0x3590B30, "40 53 48 83 EC 20 48 8B 05 ? ? ? ? 48 85 C0 75 7E B9 18 00 00 00 E8");
    F("UIWizard::addXml",          0x35863C0, "48 89 5C 24 08 57 B8 00 11 00 00 E8 ? ? ? ? 48 2B E0 48 8B D9");
    F("UIWizard::defineCondition", 0x3586470, "48 89 5C 24 08 57 48 83 EC 40 48 8B FA 48 8B D9 E8 ? ? ? ? 84 C0 75 6A");
    F("UIWizard::setDescription",  0x3593590, "48 89 5C 24 08 57 48 83 EC 20 48 8B 41 10 48 8B D9 48 8B FA");
    F("UIDescription::findTemplate", 0x3572BA0, "40 53 55 56 57 48 83 EC 28 48 8B EA 48 85 D2 0F 84 ? ? ? ?");
    // registerNamedView: rel32 of the call inside the "MouseEaterView" registrar
    C("UIWizard::registerNamedView", 0x3592DA0,
      "48 83 EC 28 48 8D 15 ? ? ? ? 48 8D 0D ? ? ? ? E8 ? ? ? ? B0 01 48 83 C4 28 C3 CC CC 48 89 5C 24 10 55", 0x12);

    // --- settings dialog / views ---
    // SettingsDialogController(this, const Preferences::Node& root, const Preferences::Path&): the call in its only
    // caller (new 0x218, then the ctor), not the ctor's own prologue, which 16.0.10 changed (navigation inlined)
    C("SettingsDialogController::ctor", 0x1EDCA30,
      "B9 18 02 00 00 E8 ? ? ? ? 48 89 44 24 40 48 85 C0 74 ? 4C 8B C7 48 8B D5 48 8B C8 E8 ? ? ? ?", 0x1D);
    // Preferences::Manager (Settings > the preference tree): the singleton pointer (null until first use) and its vslot 10
    // openEditor(this, const Path&, OpenEditorMode): opens Settings at the path, or selects it in the open dialog and brings
    // that up (mode 0 closes an open dialog already at the path; any other mode keeps it open).
    G("Preferences::gManager", 0x597EE68,
      "40 53 48 83 EC 20 48 83 3D ? ? ? ? 00 75 31 8B 0D ? ? ? ? 65 48 8B 04 25 58 00 00 00 BA 30 01 00 00 48 8B 04 C8 "
      "48 8D 1D ? ? ? ? 8B 04 02 39 05 ? ? ? ? 7F 0D 48 89 1D ? ? ? ? 48 83 C4 20 5B C3 48 8D 0D ? ? ? ? E8 ? ? ? ? "
      "83 3D ? ? ? ? FF 75 DE 48 8B CB E8", 6, 3, 8);
    F("Preferences::Manager::openEditor", 0x359D0A0,
      "48 83 EC 28 4C 8B D2 48 8B D1 48 8B 89 50 01 00 00 48 85 C9 74 17 44 89 44 24 30 4C 8D 4C 24 30 48 8B 01 48 83 C2 20");
    // Preferences::Path: std::unordered_map<int kind, std::wstring_view name> (0x40) + 16 bytes the callers zero. ctor,
    // set the Category name (kind 1; the view keeps the pointer), dtor (the map's).
    // ctor and dtor have identical twins (other map types): taken from their calls in the dialog's nav-button handler
    C("Preferences::Path::ctor", 0x1EDC880, "EB 58 48 8D 4D A7 E8 ? ? ? ? 90 0F 57 C0 F3 0F 7F 45 E7 48 8D 15", 6);
    F("Preferences::Path::setCategory", 0x359AF10,
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 50 48 8B 3A 48 8B D9 48 8B CF E8 ? ? ? ? 4C 8D 44 24 30 C7 44 24 30 01 00 00 00");
    C("Preferences::Path::dtor", 0x15D0970,
      "48 8D 45 A7 48 89 45 7F 48 8D 4D A7 E8 ? ? ? ? 41 B8 01 00 00 00 48 8B D6 48 8B CB E8", 12);
    // UView::UView(this, const Rect* (4 x int32), const char16_t* name)
    F("UView::ctor", 0x35CFB30, "48 89 5C 24 10 48 89 4C 24 08 55 56 57 48 83 EC 30 49 8B F0 48 8B EA 48 8B D9");
    // UView vslot 70: bool insertView(this, int index, UView* child). Adopts the caller's
    // reference (the parent's destructor releases its children); index = position, count = append.
    F("UView::insertView", 0x35D0D00,
      "48 89 5C 24 08 57 48 83 EC 20 49 8B D8 48 8B F9 4D 85 C0 0F 84 ? ? ? ? 49 89 48 20");
    // UView vslot 71: bool removeView(this, UView* child). Detaches, clears child->parent and
    // hands the reference back to the caller (no release).
    F("UView::removeView", 0x35D9A80, "48 89 5C 24 10 57 48 83 EC 20 F7 42 28 00 00 20 00");
    // void UView::removeViewListener(this, IViewListener*): a 9-byte thunk (view->context at +0x30, tail-jump to the listener
    // list's remove; the return value is unused). Resolved from the call in PlugZoneComponentCreator's viewRemoved (vslot 10
    // of its IViewListener, 0x36FE9B0), which passes the observed view and its own listener (creator + 0x28).
    C("UView::removeViewListener", 0x35D9B70,
      "4C 8D 46 D8 48 8B D6 4D 85 C0 49 0F 44 D4 49 8B 4E 30 E8 ? ? ? ? 4C 89 74 24 20 49 8B 06 49 8B CE FF 50 08", 18);
    // void UView::setFrame(this, const Rect* (int32 l, t, r, b in parent coordinates), bool update)
    F("UView::setFrame", 0x35DB820, "48 89 5C 24 08 57 48 83 EC 50 44 8B 0A");
    // UView* UPlugView::create(IPlugView*, double scale): host view for a VST3 IPlugView
    F("UPlugView::create", 0x36AAED0,
      "48 8B C4 55 53 56 57 41 54 41 56 41 57 48 8D 68 A1 48 81 EC 90 00 00 00 0F 29 70 B8 0F 29 78 A8 44 0F 29 40 98 44 0F 29 48 88 44 0F 28 C9");
    // UPlugView vslot 102 attached(UView* parent): creates the platform child (Win32PlugView), once per attach
    F("UPlugView::attached", 0x36AA820,
      "48 8B C4 48 89 50 10 55 53 56 57 41 54 41 55 41 56 41 57 48 8D 68 88 48 81 EC 38 01 00 00");
    // UPlugView vslot 101 removed(UView* parent): drops the platform child, then UView::removed
    F("UPlugView::removed", 0x36ABE70,
      "40 53 56 57 48 83 EC 20 48 8D 44 24 40 48 89 4C 24 40 48 89 44 24 58 48 8B F2");
    // UPlugView vslot 4: scalar deleting destructor (this, flags)
    F("UPlugView::dtor", 0x36AA770,
      "48 89 5C 24 10 48 89 4C 24 08 57 48 83 EC 20 8B FA 48 8B D9 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? "
      "48 89 41 10 48 8D 05 ? ? ? ? 48 89 41 38 48 8D 05 ? ? ? ? 48 89 41 40 48 8D 05 ? ? ? ? 48 89 41 48");
    // const char16_t* Translator::translate(this, const char16_t* context, const char16_t* key):
    // UI string lookup (skin title= / tip= text included); returns the key when untranslated
    F("Translator::translate", 0x3A8D5B0,
      "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8B EC 48 83 EC 78 49 8B F0 4C 8B E9 45 33 E4 44 89 65 A8 4D 85 C0");
    // Translator* gTranslator: global translator instance loaded by LocalizedString::get (0x3A85E80)
    G("gTranslator", 0x59A94B0,
      "40 53 48 83 EC 20 48 83 79 08 00 48 8B D9 75 59 48 8B 0D ? ? ? ? 48 85 C9 74 1E 4C 8B 03", 16, 3, 7);
    // bool walk(UView* view, Context*): Settings dialog, recursive over the view tree; follows every
    // child node's owner UView (node+0x138) and recurses into it without a null check
    F("SettingsDialog::walkViews", 0x1EE5B70,
      "40 55 53 56 57 41 56 48 8B EC 48 81 EC 80 00 00 00 48 8B F2 48 8B D9 48 8D 55 B0 E8 ? ? ? ? 90 "
      "48 8D 55 D8 48 8B CB E8 ? ? ? ? 90 45 33 F6 8B 55 B8 3B 55 E0 75 0E 48 8B 45 E8 48 39 45 C0 "
      "0F 84 ? ? ? ? 48 8D 4D B0 E8 ? ? ? ? 48 8B F8");   // unique in 16.0.5 (the shorter one matched twice)

    // --- controllers ---
    F("UValueContainer::ctor",     0x364BD90,
      "48 89 4C 24 08 53 56 57 48 83 EC 40 48 8B F9 48 8D 05 ? ? ? ? 48 89 01 C7 41 08 01 00 00 00 "
      "48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 41 10 48 8D 05 ? ? ? ? 48 89 41 18 "
      "48 8D 41 20 48 89 44 24 68 33 F6 48 89 30 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 41 10 "
      "48 8D 05 ? ? ? ? 48 89 41 18 48 8D 41 28");
    F("UValueContainer::addValue", 0x364D6A0,
      "48 89 5C 24 08 48 89 6C 24 18 56 57 41 56 48 83 EC 20 49 8B E9 41 8B F0 48 8B FA 4C 8B F1 B9 40 00 00 00");
    // (container, Binding::Value* existing, FObject* owner, int32 tag, const char* name) -> value
    F("UValueContainer::addParameter", 0x364C600, "48 89 5C 24 08 57 48 83 EC 20 4C 8B 12");
    // (this, const char16_t* initial or null); object is 0x58 bytes, FString text at +0x40
    F("Binding::StringValue::ctor", 0x3A9B020,
      "48 89 5C 24 18 48 89 74 24 20 48 89 4C 24 08 57 48 83 EC 20 48 8B F2 48 8B D9 E8 ? ? ? ? 90 "
      "48 8D 05 ? ? ? ? 48 89 03 48 8D 05 ? ? ? ? 48 89 43 10 48 8D 05 ? ? ? ? 48 89 43 18 48 8D 7B 40");
    // (this, int32 min, int32 max) -> this; object is 0x50 bytes, value = min, flags 0x202 (value-box, option-menu, radio-group)
    F("Binding::IntValue::ctor", 0x3A9F530, "48 89 5C 24 10 48 89 74 24 18 48 89 4C 24 08 57 48 83 EC 20 41 8B D8 8B FA "
      "48 8B F1 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 48 89 06 48 8D 05 ? ? ? ? 48 89 46 10");   // the vtable stores: a sibling ctor shares the prologue
    // (this) -> this; object is 0x70 bytes: a Binding::IntValue (its ctor, min 0, max 0) and the position as a double at +0x60.
    // A scroll view that names one in vertical-value keeps its range (the farthest it can scroll) and its position (pixels from the
    // top) up to date; setInt moves the view
    F("UScrollValue::ctor", 0x36C7460,
      "48 89 4C 24 08 53 48 83 EC 20 48 8B D9 45 33 C0 33 D2 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 48 89 03 48 8D 05 ? ? ? ? 48 89 43 10 "
      "48 8D 05 ? ? ? ? 48 89 43 18 C7 43 50 FF FF FF FF 33 C0 48 89 43 54");
    // (this, int32 min, int32 max, int32 def); object is 0x58 bytes (IntDefValue : IntValue : Value)
    F("Binding::IntDefValue::ctor", 0x3A9F4B0,
      "48 89 4C 24 08 53 55 56 57 48 83 EC 28 41 8B E9 41 8B D8 8B FA 48 8B F1 E8 ? ? ? ? 90 "
      "48 8D 05 ? ? ? ? 48 89 06 48 8D 05 ? ? ? ? 48 89 46 10 48 8D 05 ? ? ? ? 48 89 46 18 "
      "89 7E 44 89 5E 48 89 7E 40 C7 46 20 02 02 00 00");

    // --- zone components ---
    F("ProviderRegistry::instance", 0x37046E0, "40 53 48 83 EC 40 48 8B 05 ? ? ? ? 48 85 C0 0F 85 ? ? ? ? 84 C9");
    // bool validatePath(const char* path, std::vector<std::string>* segs): the public registry slots' path check
    // (project | mixer, then lowerzone | rightzone | leftzone | toolbar); hooked for the channel column (zonetab.cpp).
    // The pattern runs into the body: it clears segs first (0x20-byte strings, what zonetab.cpp's segCount reads).
    F("ProviderRegistry::validatePath", 0x36FD730,
      "40 55 53 56 57 41 56 41 57 48 8D 6C 24 D1 48 81 EC A8 00 00 00 48 8B F2 4C 8B F1 48 8B 1A 48 8B 7A 08 "
      "48 3B DF 74 25 48 89 5D 6F 0F 1F 44 00 00 48 8B CB E8 ? ? ? ? 48 83 C3 20 48 89 5D 6F 48 3B DF 75 EB "
      "48 8B 06 48 89 46 08 0F 57 C0 0F 11 45 A7");
    // CustomSettings::ModelCache& ModelCache::instance(): the map of CustomSettings models (the track Inspector's
    // section list is one: inspector.cpp)
    F("CustomSettings::ModelCache::instance", 0x16CEA20,
      "48 83 EC 28 8B 0D ? ? ? ? 65 48 8B 04 25 58 00 00 00 BA 30 01 00 00 48 8B 04 C8 8B 04 02 39 05 ? ? ? ? 7F 0C "
      "48 8D 05 ? ? ? ? 48 83 C4 28 C3 48 8D 0D ? ? ? ? E8 ? ? ? ? 83 3D ? ? ? ? FF 75 DF 48 8D 05 ? ? ? ? "
      "48 89 05 ? ? ? ? 48 8D 05 ? ? ? ? 48 89 44 24 30 48 89 44 24 38");
    // void TrackInspectorController::rebuild(): the Inspector built again from its template, as on a track switch
    // (0x1D906F0); every section body is made anew (inspector.cpp: a section's new height)
    F("TrackInspectorController::rebuild", 0x1D91020,
      "48 89 5C 24 08 57 48 83 EC 30 48 8B D9 48 8B 89 80 00 00 00 48 8D 7B 30 48 85 C9 74 11 33 C0 48 8B D7 "
      "48 85 DB 48 0F 44 D0 E8 ? ? ? ? 48 8B 8B 80 00 00 00 48 8D 15 ? ? ? ? E8 ? ? ? ? 48 8B 8B 80 00 00 00");

    // --- project / selection ---
    // The IID Cubase queries a target device for before getRootValue / setRootValue (its lea in ConnectionTargetController
    // 0x1BE8DE0; helper 0x189CEC0 and its 25 copies use the same one).
    G("ModRoot.iid", 0x5512F90, "E8 ? ? ? ? 48 8B 8B D8 00 00 00 4C 89 B4 24 80 00 00 00 48 85 C9 74 20 48 8B 01 4C 8D 84 24 "
                               "80 00 00 00 48 8D 15 ? ? ? ?", 0x24, 3, 7);
    G("gProject", 0x591EDE0, "48 8B 0D ? ? ? ? E8 ? ? ? ? 48 8B D0 48 8D 4C 24 20 E8 ? ? ? ? 90 48 8B D3 48", 0, 3, 7);
    // bool saveArrangement(PCubaseApplication*, PArrangement* doc, FNPath* path): writes the project file to `path`. Save,
    // Save As, Save New Version, Back up Project (it sets the document's path to the backup's, calls this, sets it back) and
    // auto save all end here (reached through the application's vslot 57, 0x1D57900). Hooked by projectdata.cpp.
    F("PCubaseApplication::saveArrangement", 0x1D580D0,
      "48 89 5C 24 08 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 10 FE FF FF 48 81 EC F0 02 00 00 4D 8B E0");
    // Back up Project's worker (File > Back up Project after its dialog; the name is ours): it builds a copy document with its
    // own temporary MRoot and writes it through saveArrangement. Not hooked; projectdata.cpp looks for it on the stack.
    F("PCubaseApplication::backupProject", 0x1D694E0,
      "48 89 4C 24 08 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 68 F9 FF FF 48 81 EC 98 07 00 00 48 8B F9");
    // bool Alert::ask(const char16_t* text, const char16_t* firstButton, const char16_t* secondButton): Cubase's own modal
    // question box (the one Back up Project asks with); true = the first button
    F("Alert::ask", 0x3ADEBC0,
      "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 E1 48 81 EC E8 00 00 00 4D 8B F8 48 8B FA 48 8B D9 33 C9 E8 ? ? ? ? "
      "4C 8B F0 4C 8B 08 49 8B 31 0F 57 C0 33 C0 0F 11 44 24 30 0F 11 44 24 40 0F 11 45 87 0F 11 45 97 0F 11 45 A7 "
      "0F 11 45 B7 0F 11 45 C7 0F 11 45 D7 0F 11 45 E7 48 89 45 F7 45 33 E4 44 89 64 24 30 0F 11 44 24 38 4C 89 64 24 48 "
      "4C 89 65 87 4C 89 64 24 48 48 C7 45 87 07 00 00 00 66 44 89 64 24 38 4C 8D 2D ? ? ? ? 4C 89 6C 24 20 4C 8D 0D ? ? ? ? "
      "BA 20 00 00 00 41 B8 03 00 00 00 48 8D 4D 8F E8 ? ? ? ? 90 44 88 65 EF 4C 89 65 F7 44 89 64 24 30");
    // Alert::IDialog* (the alert service Alert::ask wraps; arg 0). Its vslot 0 show(this, Result*, const Request*) returns
    // which button closed the box: 1..3, or 0 when it was closed without one (Esc, the title bar's X). Its body has twins
    // (other component providers): taken from Alert::ask's first call
    C("Alert::dialog", 0x3ADDE70,
      "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 E1 48 81 EC E8 00 00 00 4D 8B F8 48 8B FA 48 8B D9 33 C9 E8"
      " ? ? ? ? 4C 8B F0 4C 8B 08 49 8B 31 0F 57 C0 33 C0 0F 11 44 24 30 0F 11 44 24 40 0F 11 45 87 0F 11 45 97 0F 11"
      " 45 A7 0F 11 45 B7 0F 11 45 C7 0F 11 45 D7 0F 11 45 E7 48 89 45 F7 45 33 E4 44 89 64 24 30 0F 11 44 24 38 4C 8"
      "9 64 24 48 4C 89 65 87 4C 89 64 24 48 48 C7 45 87 07 00 00 00 66 44 89 64 24 38 4C 8D 2D ? ? ? ? 4C 89 6C 24 2"
      "0 4C 8D 0D ? ? ? ? BA 20 00 00 00 41 B8 03 00 00 00 48 8D 4D 8F E8 ? ? ? ? 90 44 88 65 EF 4C 89 65 F7 44 89 64"
      " 24 30", 36);
    F("Tracks::collectSelected", 0x2E24D20, "48 89 5C 24 10 48 89 6C 24 18 56 57 41 54 41 56 41 57 48 83 EC 30 48 8B FA 48");
    C("MSelection::listeners",   0x2764820, "E8 ? ? ? ? 48 8B 96 A0 01", 0);
    F("ListenerList::add",       0x3AE0DC0, "48 89 5C 24 18 48 89 54 24 10 57 48 83 EC 20 48 8B 41 10 48 8D 79");
    F("ListenerList::remove",    0x3AE0F20, "48 89 5C 24 08 57 48 83 EC 20 48 8B 41 18 48 8B F9 48 8B 59");

    // --- plug-in selector ---
    // int open(int64* popupIdStore, const Point* screenPt, FObject* effectTypeValue, UWindow* parent (nullable),
    //          int32 kind (0 insert effect, 1 instrument, 2 modulator), const std::function<void()>* onClosed (may be empty)):
    // Cubase's searchable plug-in popup (template SurfacePluginCollectionMenuTreeSelectorPopup), non-modal;
    // the pick is written into the value and the slot loads the plug-in itself. Returns 1 if the value is not a
    // VstEffectTypeValue. Called by InsertPluginCell (0x2AD4520) and the Modulators zone (0x1BF8AC0).
    F("PluginSelector::open", 0x1CBF3A0, "40 53 55 56 57 41 54 41 56 41 57 48 81 EC 90 00 00 00 4D 8B F9");
    // void close(int64* popupIdStore): closes the popup with that id (if still open) and zeroes the store;
    // native cells call it when they are detached or rebound (InsertPluginCell vslot101 0x2AD4E90)
    F("PluginSelector::close", 0x36A0480, "40 53 48 83 EC 30 48 8B 01 48 8B D9 48 85 C0");
    // --- track modulators ---
    // IService* Modulators::iservice(): the IService subobject (+0x10) of the process-wide Automation::Modulators::Service
    // (static, built on first use; 0x1C0E640 + 0x10). Taken from its call in removeModulatorLater's lambda (0x1BF2500,
    // call at +0x57). Its vtable is checked against RTTI before any call (cubase.cpp kModulatorSlotUses).
    C("Modulators::iservice", 0x1C0E140, "48 89 5C 24 08 57 48 83 EC 20 48 8B 59 10 48 8B F9 48 85 DB 74 61", 0x57);
    // ModulatorsUIContext::ModulatorsUIContext(this, MRoot*) (0x70 bytes; +0x18 bool keepTrack, +0x20 MTrackEvent* pinned)
    // and its non-deleting destructor: the context Cubase's breakout window copies (0x1BE0770 restores one this way).
    F("ModulatorsUIContext::ctor", 0x1BECA70,
      "48 89 4C 24 08 53 48 83 EC 20 48 8B D9 48 8D 05 ? ? ? ? 48 89 01 C7 41 08 01 00 00 00 48 8D 05 ? ? ? ? 48 89 01 "
      "48 8D 05 ? ? ? ? 48 89 01 48 89 51 10 C6 41 18 00");
    F("ModulatorsUIContext::dtor", 0x1BECAE0,
      "48 89 4C 24 08 53 48 83 EC 20 48 8B D9 48 8D 05 ? ? ? ? 48 89 01 48 83 C1 30 48 89 4C 24 38 48 89 4C 24 40");
    // UWindow* openBreakout(const ModulatorsUIContext&): new ModulatorsBreakoutWindowController (copies the context),
    // then 0x1BE1140: an open breakout window of the same pinned track is brought to front, else a new one is opened.
    F("Modulators::openBreakout", 0x1C00980, "40 53 48 83 EC 30 48 8B D9 B9 B8 01 00 00");
    // --- Cubase's Modulators panel hosted in a mod canvas ---
    // ModulatorsBreakoutWindowController::ModulatorsBreakoutWindowController(this, const ModulatorsUIContext&): 0x1B8 B
    // (openBreakout's operator new above); copies the context into a new 0x70 one at +0xC8, TrackModulatorsViewController
    // init (0x1BFAE10, flag 1), project listener at +0x1A8.
    F("ModulatorsBreakoutWindowController::ctor", 0x1BE1220,
      "48 89 4C 24 08 53 55 56 57 41 56 48 83 EC 30 48 8B DA 48 8B F1 33 ED 89 6C 24 20");
    // Primary vslot 25 of each controller, the toolbar's open-in-window / open-in-Lower-Zone switch ("openInLowerzoneWindow"
    // changes -> 0x1BFCC90 tag 2 -> vslot 25). Lower Zone (0x1BFBD30): openBreakout(this->context), checked by its code
    // and jump target in cubase.cpp (isLowerzoneOpenInWindow; its bytes also open 0x2BC1140, so no signature here);
    // breakout: open the Lower Zone tab (0x1C008D0) then close its own window (below). The panel's controller takes the
    // Lower Zone's (cubase.cpp, modPanel*), with the Lower Zone's isInLowerzone (vslot 26: mov al,1).
    F("ModulatorsBreakoutWindowController::openInLowerzone", 0x1BE1D50,
      "40 53 48 83 EC 20 48 8B D9 48 8B 89 C8 00 00 00 E8 ? ? ? ? 48 8B CB");
    // Closes the breakout window through its weak ref at +0x1B0 (WeakAddressRef, +0x10 = the UWindow's +0x20); the project
    // listener (0x1BE1810) calls it when the context's project closes. Not called by the core: its signature verifies those
    // two offsets for modulatorsPanelBindWindow.
    F("ModulatorsBreakoutWindowController::closeWindow", 0x1BE1D80,
      "40 53 48 83 EC 20 48 8B 81 B0 01 00 00 48 8B D9 48 85 C0 74 4E 48 8B 48 10 48 85 C9 74 45 E8 ? ? ? ? 84 C0 74 3C "
      "48 8B 9B B0 01 00 00 48 8B 4B 10 48 85 C9 74 11 E8 ? ? ? ? 84 C0 75 08 48 C7 43 10 00 00 00 00 48 8B 53 10 33 C0 "
      "48 85 D2 48 8D 4A E0");
    // Core::WeakAddressRef* get(address): the weak reference 0x1BE1140 stores at +0x1B0 for the window (UWindow + 0x20).
    F("WeakAddressRef::get", 0x3ADF760, "48 89 5C 24 20 57 48 83 EC 30 48 89 4C 24 40");
    // Win32 plug-in frame (Win32Factory vslot 17 -> 0x3920190 -> here): makes the "SteinbergPluginWrapper" child window a
    // UPlugView's IPlugView attaches to (Win32PlugView, 0x88 B; returns its +0x10, the HWND at +0x30 from there). The
    // parent is the HWND of the view's window, or that window's root (GetAncestor GA_ROOT) when the IPlugView has interface
    // 2CEA49FE-5278-1248-A7CE-0FDF8584EA3C (Steinberg's modulators do): placed at window coordinates, a modulator GUI in
    // a window that is not a top-level one lands off its card. Hooked by topbar.cpp for the core's hosted Cubase views.
    F("Win32PlugFrame::create", 0x39365E0,
      "40 55 53 56 57 41 54 41 56 41 57 48 8D 6C 24 D9 48 81 EC C0 00 00 00 48 8B F1 45 33 FF");
    // Inside close: UWindow* UDesktop::findWindow(UDesktop*, IWindowFilter*) with a
    // PopupTreeControlWindowFilter {vtable, int64 popupId} on the stack -> non-null while the popup is open.
    C("UDesktop::findWindow", 0x3640E90,
      "40 53 48 83 EC 30 48 8B 01 48 8B D9 48 85 C0 74 77 48 8B 0D ? ? ? ? 48 85 C9 74 5E 48 8D 15 ? ? ? ? "
      "48 89 7C 24 40 48 89 54 24 20 48 8D 54 24 20 48 89 44 24 28 E8 ? ? ? ?", 0x38);
    G("PopupTreeControlWindowFilter::vftable", 0x4721E88,
      "40 53 48 83 EC 30 48 8B 01 48 8B D9 48 85 C0 74 77 48 8B 0D ? ? ? ? 48 85 C9 74 5E 48 8D 15 ? ? ? ? "
      "48 89 7C 24 40", 0x1D, 3, 7);
    // AppSceneImpl* instance(): the AppUI scene behind the dark theme (Settings > Appearance).
    // Scene = instance+0x10; Scene vslot 7 getAlgorithm; Algorithm vslot 6 getColor(u16 role).
    F("AppScene::instance", 0x36C82B0, "40 55 53 56 57 41 56 48 8B EC 48 81 EC 80 00 00 00 8B 0D ? ? ? ?");
    // int8 roleOffset(u16 role): Cubase's per-role offset table (signed percent, RVA 0x5523F60) is the lea in
    // its first bytes. Reached through the call in Algorithm::getColor (0x3734A40) after the override check.
    C("Algorithm::roleOffset", 0x3843D20,
      "48 89 5C 24 08 57 48 83 EC 30 48 8B 01 0F B7 FA 48 8B D9 FF 50 48 85 C0 75 ? 0F B7 CF E8", 0x1D);
    // int getLanguage(): Cubase's UI language index (globals set by 0x3ACF250 from the language setting; when
    // unset, derived from GetUserDefaultUILanguage). The skin font conditions come from it (0x1D3F5C3): ASIAN_FONTS
    // for 3 / 9 / 0x11, then JAPANESE_FONTS 3, CHINESE_FONTS 9, KOREAN_FONTS 0x11.
    F("Localization::getLanguage", 0x3AD7150, "80 3D ? ? ? ? 00 74 07 8B 05 ? ? ? ? C3 E9");
    // UDesktop* gDesktop; (gDesktop + 0x60)->vslot3(Point*) = current mouse position in Cubase screen coordinates
    G("gDesktop", 0x59811B0, "48 83 EC 28 4C 8B C1 48 8D 15 ? ? ? ? 48 8B 0D ? ? ? ? E8 ? ? ? ? 48 85 C0 74 11 48 8B 10",
      14, 3, 7);

    // --- Cubase's crash protection, "unstable" mode ---
    // int64 report(void* (unused), EXCEPTION_POINTERS*): the UI loop's fault path (Context slot 12): dump (once per
    // process), unstable + CrashNotification.txt, then the "A serious problem has occurred" MessageBox (once per process)
    F("CrashHandler::report", 0x37BD4A0,
      "48 81 EC 98 00 00 00 48 8D 4C 24 20 E8 ? ? ? ? 90 48 8D 15 ? ? ? ? 48 8B 0D ? ? ? ? E8");
    // bool isUnstable() / void setUnstable(): the two calls at the start of markUnstable (0x3ABE630, writes
    // CrashNotification.txt); both read / write one process-wide byte (0x599DF29)
    C("CrashHandler::isUnstable", 0x3ACD620,
      "40 53 55 56 57 48 81 EC B8 09 00 00 48 8B F2 48 8B F9 33 ED E8 ? ? ? ? 84 C0 0F 85 ? ? ? ? E8 ? ? ? ? B9 E8 00 00 00", 0x14);
    C("CrashHandler::setUnstable", 0x3ACDE50,
      "40 53 55 56 57 48 81 EC B8 09 00 00 48 8B F2 48 8B F9 33 ED E8 ? ? ? ? 84 C0 0F 85 ? ? ? ? E8 ? ? ? ? B9 E8 00 00 00", 0x21);

    // --- embedded plug-in GUIs & Lower Zone height ---
    // UWindow* VstCtrlEffect::openEditorWindow(this, const FString* title, int32, int32, bool): vslot 158
    F("VstCtrlEffect::openEditorWindow", 0x2B8B7D0,
      "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 E9 48 81 EC E8 00 00 00 41 8B F9 45 8B F0");
    // bool VstCtrlEffect::closeEditorWindow(this): clears tag 0x1005 and closes UWindow (visible or hidden)
    F("VstCtrlEffect::closeEditorWindow", 0x2B893A0,
      "48 89 5C 24 08 57 48 83 EC 20 48 8B F9 33 D2 48 81 C1 20 03 00 00 48 8B 01 FF 90 D8 00 00 00");
    // UWindow* UDesktop::findWindowByController(UDesktop*, void* controller)
    F("UDesktop::findWindowByController", 0x3640CD0,
      "48 83 EC 38 48 8D 05 ? ? ? ? 48 89 54 24 28 48 8D 54 24 20 48 89 44 24 20 E8 A1 01 00 00 48 83 C4 38 C3");
    // void UView::setSizeConstraints(UView*, const SizeConstraints*)
    F("UView::setSizeConstraints", 0x35DBFA0,
      "40 53 48 83 EC 20 48 8B D9 48 8B 49 30 E8 ? ? ? ? E8 ? ? ? ? 48 8B 53 30 48 8B C8 4C 8B 00 48 83 C4 20 5B 49 FF 20");
    // void LowerZoneHeightPersistency::save(this, const std::string* tabName): persists item:content heights into TabStorage
    F("LowerZoneHeightPersistency::save", 0x1DA20A0,
      "48 89 5C 24 08 55 56 57 41 56 41 57 48 83 EC 40 48 8B EA 4C 8B F1 C7 44 24 20 00 00 00 00 48 83 7A 10 00");
    // bool InnerResizeHandler::mouseMove(this, const MouseEvent*): manual divider drag (runs resize + relayout)
    F("InnerResizeHandler::mouseMove", 0x38236C0,
      "48 89 5C 24 08 57 48 81 EC B0 00 00 00 48 8B D9 4C 8D 42 18");

    // --- plug-in window top-bar controls (VSTFxHeader) ---
    // int32* UView::localToScreen(UView*, int32 pt[2]): converts view-local DIPs to Cubase screen units
    F("UView::localToScreen", 0x35D2260,
      "48 89 5C 24 10 57 48 83 EC 20 33 C0 48 8B FA 48 89 44 24 30 48 8D 54 24 30 48 8B 01 48 8B D9 FF 90 20 03 00 00 8B 44 24 30 48 8B CB");
    // UMenu native popups (VstFileMenu, Functions ContextMenu, Focus QC lock menu)
    F("UMenu::ctor", 0x366A240,
      "48 89 5C 24 10 48 89 4C 24 08 57 48 83 EC 30 48 8B F9 C7 44 24 20 00 00 00 00 E8 ? ? ? ?");
    F("UMenu::addItem", 0x366CFE0,
      "40 53 55 56 57 48 83 EC 38 49 8B F1 41 8B E8");
    F("UMenu::cleanupSeparators", 0x366D200,
      "48 89 5C 24 10 48 89 6C 24 18 56 57 41 56 48 83 EC 30 48 8B E9 45 33 F6 4C 8B 89 E0 00 00 00");
    F("UMenu::popup", 0x3670D60,
      "48 89 5C 24 18 48 89 54 24 10 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 F1");
    // FMessage / FString (ContextMenu dispatch & StringListValue item readout)
    F("FMessage::ctor", 0x3A927C0,
      "48 89 5C 24 10 48 89 4C 24 08 57 48 83 EC 20 48 8B F9 48 8D 05 ? ? ? ? 48 89 01 C7 41 08 01 00 00 00 "
      "48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 41 10 48 8D 05 ? ? ? ? 48 89 41 18 48 8D 59 20");
    F("FMessage::dtor", 0x3A92A20,
      "48 89 4C 24 08 53 48 83 EC 20 48 8B D9 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 41 10 48 8D 05 ? ? ? ? 48 89 41 18 48 8D 41 38");
    F("FMessage::setObject", 0x3A92CF0,
      "48 83 EC 38 45 0F B6 C9 48 83 C1 20");
    F("FMessage::setInt", 0x3A92D10,
      "48 89 5C 24 10 48 89 6C 24 18 56 57 41 54 41 56 41 57 48 83 EC 20 4D 8B F8 48 8B EA 4C 8D 71 38 49 8B CE E8 ? ? ? ? "
      "48 8B D8 48 85 C0 0F 85 ? ? ? ? B9 48 00 00 00 E8 ? ? ? ? 48 8B D8 48 89 44 24 50 41 BC 01 00 00 00 48 85 C0 74 67");
    F("FString::ctor", 0x3B85AD0,
      "48 89 4C 24 08 48 8D 05 ? ? ? ? 48 89 01 48 C7 41 08 00 00 00 00");
    F("FString::dtor", 0x3B85B10,
      "48 89 4C 24 08 53 48 83 EC 20 48 8B D9 48 8D 05 ? ? ? ? 48 89 01 48 8B 49 08 48 85 C9 74 15 FF 15 ? ? ? ?");
    // Native UPopupWindow & UWindow helpers (VST Quick Controls & Modulators popups)
    F("UPopupWindow::ctor", 0x36D5E00,
      "48 89 4C 24 08 53 48 83 EC 20 48 8B D9 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 48 89 03 48 8D 05 ? ? ? ? 48 89 43 10 48 8D 05 ? ? ? ? 48 89 43 38 33 C0");
    F("UWindow::setFlag", 0x35F5DF0,
      "40 53 4C 8B 59 50");
    F("UWindow::setCloseOnDeactivate", 0x35F6A70,
      "44 8B 41 40 41 8B C0 0F BA F0 0C");
    F("UWindow::close", 0x35F6EE0,
      "40 53 48 83 EC 20 8B 41 40 48 8B D9 0F BA E0 09");
    // UHostPlugView::create(UView*, bool, bool renderScale) -> IPlugView*: Cubase's own wrapper that hosts one of its views
    // in a child window of an HWND through the VST3 IPlugView contract (attached / onSize / removed); the Modulations drawer
    F("UHostPlugView::create", 0x35CC870,
      "40 53 55 56 57 48 83 EC 28 0F B6 EA 48 8B F1 45 84 C0");
    // Preset browser (MediaBay + multi-program PPresetChoiceController)
    F("VstCtrlInternalEffect::openPresetBrowser", 0x207A750,
      "40 55 53 56 57 41 56 48 8D 6C 24 C9 48 81 EC A0 00 00 00 48 8B F2 48 8B D9");
    F("PPresetChoiceController::ctor", 0x29AFD80,
      "48 89 5C 24 10 48 89 74 24 18 48 89 4C 24 08 57 48 83 EC 30 49 8B F9 48 8B D9 E8 ? ? ? ?");
    F("PPresetChoiceController::openPopup", 0x29B0C90,
      "48 89 5C 24 10 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 D9 48 81 EC C0 00 00 00 48 8B DA 4C 8B E9");
    F("PPresetChoiceController::walkPrograms", 0x29B0FE0,
      "48 89 5C 24 10 48 89 4C 24 08 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 F1 48 81 EC C0 00 00 00 4D 8B F9 49 8B F0");
    // VST Quick Controls & Modulation Connections panel view factories
    F("VstCtrlEffect::createQuickControlsView", 0x2BBE650,
      "48 89 5C 24 10 55 56 57 48 83 EC 40 33 ED");
    F("Modulators::createPluginConnectionsView", 0x1C00C20,
      "40 53 48 83 EC 30 48 8B D9 B9 38 01 00 00");
    // Focus Quick Controls (PFocusedQuickControlsFollower singleton + helpers)
    G("gFocusedQuickControlsFollower", 0x59174B0,
      "40 53 55 56 57 41 54 41 56 41 57 48 83 EC 50 48 8B D9 48 8B 35 ? ? ? ?", 18, 3, 7);
    F("PFocusedQuickControlsFollower::resolveFocusedDevice", 0x25A7EF0,
      "48 89 5C 24 08 57 48 83 EC 50 48 8B F9 E8 ? ? ? ? 48 8B 10");
    F("PFocusedQuickControlsFollower::setLocked", 0x25A9750,
      "44 89 81 A8 04 00 00");
    // void selectSlot(PQuickControls* node, Binding::Value* QDestination<n>): the slot learn assigns, only while QCLearn > 0
    // (Cubase's QC views call it on a click, 0x2AD5A60)
    F("PQuickControls::selectSlot", 0x29F4850,
      "48 89 6C 24 18 57 48 83 EC 20 48 8B F9 48 8B EA 48 81 C1 78 04 00 00");
    F("Binding::StringValue::setString", 0x3A9B7E0,
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 40 48 8B FA 48 8B D9 41 B8 FF FF FF FF 48 8D 4C 24 20 E8 ? ? ? ? 90 "
      "45 33 C0 48 8D 54 24 20 48 8D 4B 40 E8 ? ? ? ? 90 48 8D 0D ? ? ? ? 48 89 4C 24 20 85 C0 74 23 41 B1 01 41 B8 FF FF FF FF "
      "48 8B D7 48 8D 4B 40 E8 ? ? ? ? 48 8B 03 BA 01 00 00 00 48 8B CB FF 50 50 48 8B 5C 24 50");

    // --- MixConsole History & synth slots ---
    // bool shouldTrack(PDeviceNode* dev, Binding::Value* val): MixConsole History gatekeeper predicate
    F("MixerHistory::shouldTrack", 0x2CFFBF0,
      "48 89 5C 24 20 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 D9 48 81 EC B0 00 00 00 48 8B F2");
    // void GDeviceChange::initFromInstanceId(GDeviceChange*, uint64_t instanceId): binds PMixerChannel & listener
    F("MixerHistory::GDeviceChange::initFromInstanceId", 0x2CFBBD0,
      "48 89 5C 24 18 48 89 74 24 20 57 48 83 EC 30 48 8B DA");
    // ChangeFollower::IInstanceRepository* instanceRepository(): call inside initFromInstanceId (+0x1F)
    C("ChangeFollower::instanceRepository", 0x194C580,
      "48 89 5C 24 18 48 89 74 24 20 57 48 83 EC 30 48 8B DA 48 8B F9 33 F6 89 74 24 20 48 89 51 30 E8 ? ? ? ?", 0x1F);
    // Steinberg::FObject::iid (16-byte GUID): lea inside initFromInstanceId (+0x45)
    G("FObject::iid", 0x59B0608,
      "48 89 5C 24 18 48 89 74 24 20 57 48 83 EC 30 48 8B DA 48 8B F9 33 F6 89 74 24 20 48 89 51 30 E8 ? ? ? ? "
      "4C 8B 00 48 8B D3 48 8B C8 41 FF 50 70 33 DB 48 89 5C 24 40 48 85 C0 74 3E 4C 8B 08 4C 8D 44 24 40 48 8D 15 ? ? ? ?",
      0x45, 3, 7);
    // Steinberg::IUpdateHandler* gUpdateHandler (the UpdateHandler's +0x10 subobject; its IUpdateManager is at +8):
    // the mov inside the FObject::removeDependent stub (0x3B89D70), which forwards to it
    G("gUpdateHandler", 0x59B05E0,
      "4C 8B C9 48 8B 0D ? ? ? ? 48 85 C9 74 0D 48 8B 01 4C 8B C2 49 8B D1 48 FF 60 20", 3, 3, 7);
    // uint32_t IUpdateManager::cancelUpdates(IUpdateManager*, FObject*): drops every deferred update queued for the
    // object (vtable 0x483BFC0 slot 3); 0 on success, 1 when the object has no FObject interface
    F("IUpdateManager::cancelUpdates", 0x3B92DB0,
      "40 53 55 56 57 41 56 41 57 48 81 EC 88 00 00 00 4C 8B F1 45 33 FF");
    // int32_t IUpdateManager::triggerDeferredUpdates(IUpdateManager*, FObject*): dispatches the updates queued by deferUpdate()
    // now, for the object or (null) for every object: what Cubase's own idle does (vtable 0x483BFC0 slot 4); 0 on success
    F("IUpdateManager::triggerDeferredUpdates", 0x3B93FD0,
      "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 E1 48 81 EC B8 00 00 00 48 8B FA");
    // VSTMixerDevice* gVstMixer (+0x960 = "VST Instruments" ASlotFolder): load in ASynthSlot::vslot 146
    G("gVstMixer", 0x59517E0,
      "B8 FF FF FF FF 48 8D 54 24 58 48 8D 4C 24 40 E8 ? ? ? ? 90 48 8B 05 ? ? ? ? 48 8B 98 60 09 00 00 48 85 DB 74 6B",
      0x15, 3, 7);
    // VSTSynthChannel* ASynthSlot::getOutputChannel(ASynthSlot*, int32_t outputIndex): read-only active output lookup
    F("ASynthSlot::getOutputChannel", 0x16566A0,
      "48 83 EC 28 48 8B 89 98 06 00 00 48 85 C9 74 54 E8 ? ? ? ? 48 85 C0 74 4A 48 8B C8 48 89 5C 24 20 E8 ? ? ? ?");
    // uintptr_t ASynthSlot::setFx(ASynthSlot*, const SetFxParams*): vslot 138, wraps APluginSlot::setFx in SetFxScope
    F("ASynthSlot::setFx", 0x165AAC0,
      "48 89 5C 24 10 57 48 83 EC 60 48 8B DA 48 8B F9 48 89 4C 24 70");
    // void TrackedCallListener::commitIdle(TrackedCallListener*): idle pending-value commit loop (sole caller of commitKey)
    F("MixerHistory::TrackedCallListener::commitIdle", 0x2CFF7C0,
      "40 53 55 56 57 48 83 EC 48 48 8B E9 E8 ? ? ? ? 48 8B F8 48 8B CD E8 ? ? ? ? 48 8B D8 E8 ? ? ? ?");
    // ProjectData* TrackedCallListener::getProjectData(TrackedCallListener*): call at +0x0C inside commitIdle
    C("MixerHistory::TrackedCallListener::getProjectData", 0x2CFA7D0,
      "40 53 55 56 57 48 83 EC 48 48 8B E9 E8 ? ? ? ? 48 8B F8 48 8B CD E8 ? ? ? ? 48 8B D8 E8 ? ? ? ?", 0x0C);
    // Lego::Components::Context* Lego::components(): call at +0x1F inside commitIdle
    C("Lego::components", 0x1A34890,
      "40 53 55 56 57 48 83 EC 48 48 8B E9 E8 ? ? ? ? 48 8B F8 48 8B CD E8 ? ? ? ? 48 8B D8 E8 ? ? ? ?", 0x1F);
    // Binding::Value* TrackedCallListener::resolveValueKey(const ValueKey*): resolves {instanceId, tag} to live Value
    F("MixerHistory::TrackedCallListener::resolveValueKey", 0x2CFB0F0,
      "48 89 5C 24 10 57 48 83 EC 20 48 8B F9 E8 ? ? ? ? 48 8B 17 48 8B C8 4C 8B 00 41 FF 50 70 33 DB 48 89 5C 24 30");
    // bool TrackedCallListener::erasePendingKey(PendingMap* map, const ValueKey* key): erases key from projData+0x00/+0x50/+0x60
    F("MixerHistory::TrackedCallListener::erasePendingKey", 0x2CFF050,
      "40 53 56 57 41 56 48 83 EC 38 48 8B 39 48 8B F2 4C 8B F1 4C 8B D7 48 8B 47 08 4C 8B C0 80 78 19 00 75 44");
    // size_t DirtyNode int64-tree _Erase_range (0x2CEF9F0, sole caller 0x2CF3DC0 @ 0x2CF3FF2 on *(this+0x28)+0x10).
    // Not std::set<ValueKey>'s own routine (Cubase only inserts/clears stagedKeys +0x70). Safe for +0x70 on 16.0.5.174
    // because it only walks _Tree_node_base links, calls 0x1A57D40 (the exact clear commitKey uses on +0x70) for a full
    // tree, or unlinks via 0x16F37A0 and frees via 0x3B9AFFC -> CRT free without touching value bytes or destructors.
    // Re-check on any other Cubase build before widening kVerifiedBuild (R2-D1).
    C("MixerHistory::TrackedCallListener::eraseStagedRange", 0x2CF5AD0,
      "48 8B 00 EB 04 48 8B 40 10 80 78 19 00 74 E8 4C 89 4C 24 30 48 89 4C 24 38 48 8D 54 24 30 49 8D 4B 10 E8 ? ? ? ? 48 8B 5C 24 78 48 8B AC 24", 0x22);
    // void TrackedCallListener::commitKey(TrackedCallListener*, const ValueKey*): drains pending key & commits staged action
    F("MixerHistory::TrackedCallListener::commitKey", 0x2CF8B10,
      "48 8B C4 48 89 58 08 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 A0 48 81 EC 60 01 00 00 0F 29 70 B8 0F 29 78 A8 44 0F 29 40 98 44 0F 29 48 88 48 8B FA 48 8B F1 E8 ? ? ? ?");
    // VstHistoryHost* VstHistoryHost::instance(): call at +0x10 inside commitKey (0x2CF2AE7 -> 0x2CF2AF7)
    C("VstHistoryHost::instance", 0x2CFA530,
      "48 8B D7 49 8B CE E8 ? ? ? ? E9 ? ? ? ? E8 ? ? ? ? 48 89 45 E0 48 8B 40 18 48 89 45 A0 48 85 C0 0F 84", 0x10);
    // vst-history 0.2 (whole-preset Undo):
    // uint64_t GDeviceChange::doUndo(GDeviceChange*) / doRedo: vslot 26 / 27 bodies (0x2CF9840 / 0x2CF8DD0), run inside SystemCallScope
    F("MixerHistory::GDeviceChange::doUndo", 0x2CF7A40,
      "48 89 5C 24 20 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 10 FE FF FF");
    F("MixerHistory::GDeviceChange::doRedo", 0x2CF7690,
      "40 55 53 56 57 41 56 48 8D AC 24 30 FF FF FF 48 81 EC D0 01 00 00 48 8B F9");
    // GDeviceChange scalar deleting destructor (vslot 4, size 0x150): only used for this class
    F("MixerHistory::GDeviceChange::deletingDtor", 0x2CF5490,
      "48 89 5C 24 10 48 89 4C 24 08 57 48 83 EC 20 8B FA 48 8B D9 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 41 10 48 8B 41 58");
    // int32_t IComponentHandler::restartComponent(effect + 0x480, flags) and bool VstCtrlInternalEffect::loadPreset(effect, stream, ...)
    F("VstCtrlInternalEffect::restartComponent", 0x20790C0,
      "48 89 5C 24 08 48 89 6C 24 10 56 57 41 54 41 56 41 57 48 81 EC 80 00 00 00 48 63 F2");
    F("VstCtrlInternalEffect::loadPreset", 0x206EAB0,
      "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 08 F4 FF FF");
    // vst-history 0.4 (own MixConsole History entry for state changes that touch no host parameter): the construction sequence
    // of commitKey 0x2CF2A30 (0x2CF3312 .. 0x2CF3574 builds a GDeviceAction + GDeviceChange, 0x2CF3849 commits it). Call targets are
    // taken from commitKey itself (offset of the E8 from its start): they follow commitKey if the build only moves it, NOT if its bytes
    // change - resolve does not check that the byte at the offset is an E8 (hooks.cpp), so on any other Cubase build the offsets below must
    // be derived again (the mods that use them pin the exact build). FString::ctor (change+0x40, call 0x2CF34D7) is the existing entry in
    // the skin block above.
    // void* Cubase::allocate(size_t): the allocator behind every `new` of these objects (call 0x2CF3317, size 0x120)
    C("Cubase::allocate", 0x3BA2FD4,
      "48 8B C4 48 89 58 08 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 A0 48 81 EC 60 01 00 00 0F 29 70 B8 0F 29 78 A8 44 0F 29 40 98 44 0F 29 48 88 48 8B FA 48 8B F1 E8 ? ? ? ?", 0x8E7);
    // GDeviceAction::ctor(this) (object 0x120 bytes; call 0x2CF332B)
    C("MixerHistory::GDeviceAction::ctor", 0x2CF14E0,
      "48 8B C4 48 89 58 08 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 A0 48 81 EC 60 01 00 00 0F 29 70 B8 0F 29 78 A8 44 0F 29 40 98 44 0F 29 48 88 48 8B FA 48 8B F1 E8 ? ? ? ?", 0x8FB);
    // GDeviceChange base ctor (object 0x150 bytes; call 0x2CF348D), then the vtables, then these member ctors in order:
    C("MixerHistory::GDeviceChange::baseCtor", 0x35E47C0,
      "48 8B C4 48 89 58 08 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 A0 48 81 EC 60 01 00 00 0F 29 70 B8 0F 29 78 A8 44 0F 29 40 98 44 0F 29 48 88 48 8B FA 48 8B F1 E8 ? ? ? ?", 0xA5D);
    C("MixerHistory::GDeviceChange::initMember68", 0x1BE2260,
      "48 8B C4 48 89 58 08 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 A0 48 81 EC 60 01 00 00 0F 29 70 B8 0F 29 78 A8 44 0F 29 40 98 44 0F 29 48 88 48 8B FA 48 8B F1 E8 ? ? ? ?", 0xACA);   // change+0x68 and +0xE8
    C("MixerHistory::GDeviceChange::initMember88", 0x2CF0540,
      "48 8B C4 48 89 58 08 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 A0 48 81 EC 60 01 00 00 0F 29 70 B8 0F 29 78 A8 44 0F 29 40 98 44 0F 29 48 88 48 8B FA 48 8B F1 E8 ? ? ? ?", 0xAD8);
    C("MixerHistory::GDeviceChange::initMemberA8", 0x2CF06A0,
      "48 8B C4 48 89 58 08 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 A0 48 81 EC 60 01 00 00 0F 29 70 B8 0F 29 78 A8 44 0F 29 40 98 44 0F 29 48 88 48 8B FA 48 8B F1 E8 ? ? ? ?", 0xAE6);
    C("MixerHistory::GDeviceChange::initMemberC8", 0x2CF0960,
      "48 8B C4 48 89 58 08 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 A0 48 81 EC 60 01 00 00 0F 29 70 B8 0F 29 78 A8 44 0F 29 40 98 44 0F 29 48 88 48 8B FA 48 8B F1 E8 ? ? ? ?", 0xAF4);
    C("MixerHistory::GDeviceChange::initMember108", 0x2CF0800,
      "48 8B C4 48 89 58 08 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 A0 48 81 EC 60 01 00 00 0F 29 70 B8 0F 29 78 A8 44 0F 29 40 98 44 0F 29 48 88 48 8B FA 48 8B F1 E8 ? ? ? ?", 0xB10);  // change+0x108 and +0x128
    // void GDeviceChange::formatName(change): "<device name> / <parameter name>" into the action title and the change's text (call 0x2CF356F)
    C("MixerHistory::GDeviceChange::formatName", 0x2CFC6C0,
      "48 8B C4 48 89 58 08 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 A0 48 81 EC 60 01 00 00 0F 29 70 B8 0F 29 78 A8 44 0F 29 40 98 44 0F 29 48 88 48 8B FA 48 8B F1 E8 ? ? ? ?", 0xB3F);
    // void GAction::append(action, IGActionTarget* = change+0x10, char 0) (call 0x2CF36DB)
    C("GAction::append", 0x35E4DE0,
      "48 8B C4 48 89 58 08 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 A0 48 81 EC 60 01 00 00 0F 29 70 B8 0F 29 78 A8 44 0F 29 40 98 44 0F 29 48 88 48 8B FA 48 8B F1 E8 ? ? ? ?", 0xCAB);
    // GAction::commitStep(action), GDeviceAction::pushToUndoManager(action): the last two calls of commitKey (0x2CF3849 / 0x2CF3852)
    C("GAction::commitStep", 0x35E5360,
      "48 8B C4 48 89 58 08 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 A0 48 81 EC 60 01 00 00 0F 29 70 B8 0F 29 78 A8 44 0F 29 40 98 44 0F 29 48 88 48 8B FA 48 8B F1 E8 ? ? ? ?", 0xE19);
    C("MixerHistory::GDeviceAction::pushToUndoManager", 0x2CFE850,
      "48 8B C4 48 89 58 08 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 A0 48 81 EC 60 01 00 00 0F 29 70 B8 0F 29 78 A8 44 0F 29 40 98 44 0F 29 48 88 48 8B FA 48 8B F1 E8 ? ? ? ?", 0xE22);
    // void GAction::setTitle(action, const char16_t*): FString::assign on action+0x78 (what formatName calls)
    F("GAction::setTitle", 0x35E6400, "48 83 C1 78 41 B1 01 41 B8 FF FF FF FF E9 ? ? ? ?");

    // --- Edit History for mods (core undo API, undo.cpp) ---
    // Besides these: Cubase::operatorNew, GAction::ctor / addCommand / setTitle, EditStep::undo, GCommand::perform and
    // GUndoManager::addDoneAction (checked against the IUndoManager vtable, never called by address). Mods hook
    // addDoneAction and EditStep::undo / redo: the core calls them through vtables (or through the hook) and no check
    // here reads their bytes after start.
    // GActionTarget::ctor(this): FObject refcount 1, the two GActionTarget vtables, state 0 (object 0x20 bytes)
    F("GActionTarget::ctor", 0x35E47C0,
      "48 89 4C 24 08 48 8D 05 ? ? ? ? 48 89 01 C7 41 08 01 00 00 00 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 01 "
      "48 8D 05 ? ? ? ? 48 89 41 10 C7 41 18 00 00 00 00 48 8B C1 C3 48 89 4C 24 08");
    // GActionTarget's primary vtable (29 slots) and its IActionTarget sub-object's (+0x10, 9 slots): the ctor's last two lea
    G("GActionTarget::vftable", 0x41A22E8,
      "48 89 4C 24 08 48 8D 05 ? ? ? ? 48 89 01 C7 41 08 01 00 00 00 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 01 "
      "48 8D 05 ? ? ? ? 48 89 41 10 C7 41 18 00 00 00 00 48 8B C1 C3 48 89 4C 24 08", 0x20, 3, 7);
    G("GActionTarget::vftableIActionTarget", 0x41A23D8,
      "48 89 4C 24 08 48 8D 05 ? ? ? ? 48 89 01 C7 41 08 01 00 00 00 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 01 "
      "48 8D 05 ? ? ? ? 48 89 41 10 C7 41 18 00 00 00 00 48 8B C1 C3 48 89 4C 24 08", 0x2A, 3, 7);
    // void GActionTarget::dtor(this): the vtables back to GActionTarget's, then FObject::dtor; frees nothing
    F("GActionTarget::dtor", 0x35E48A0,
      "48 89 4C 24 08 48 83 EC 28 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 41 10 48 83 C4 28 E9 ? ? ? ? "
      "CC CC CC CC CC CC CC CC CC 48 89 5C 24 08 48 89 74 24 10");
    // GUndoManager's IUndoManager (+0x10, what MRoot holds) and grouping (+0x78) vtables: the lea in GUndoManager::ctor
    G("GUndoManager::vftableIUndoManager", 0x47918B8,
      "48 89 5C 24 18 48 89 4C 24 08 56 57 41 56 48 83 EC 20 48 8B F9 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 48 89 07 "
      "48 8D 05 ? ? ? ? 48 89 47 10 48 8D 05 ? ? ? ? 48 89 47 18 48 8D 05 ? ? ? ? 48 89 47 78", 0x25, 3, 7);
    G("GUndoManager::vftableGrouping", 0x47919C8,
      "48 89 5C 24 18 48 89 4C 24 08 56 57 41 56 48 83 EC 20 48 8B F9 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 48 89 07 "
      "48 8D 05 ? ? ? ? 48 89 47 10 48 8D 05 ? ? ? ? 48 89 47 18 48 8D 05 ? ? ? ? 48 89 47 78", 0x3B, 3, 7);
    // IUndoManager* (): gActionGlobals + 0x08, the manager commands without a project fall back to;
    // void (IUndoManager*): sets it (null: gActionGlobals + 0x10, the default one)
    F("GActionGlobals::activeUndoManager", 0x35E57D0, "48 83 EC 28 E8 ? ? ? ? 48 8B 40 08");
    F("GActionGlobals::setActiveUndoManager", 0x35E5FC0, "40 53 48 83 EC 20 48 8B D9 E8 ? ? ? ? 48 85 DB");
    // ChangeFollower::CallScope<SystemCallScope>::ctor(this) (0x38 B, sets kind = 2 at +0x18 and notifies
    // BaseListenerList + SystemCallScope's listener list so MixerHistory::TrackedCallListener suppresses MixConsole
    // History recording during undo/redo, matching MCommand::perform 0x2712CB0 and GDeviceChange::undo/redo). Pattern
    // runs through `mov qword ptr [rbx+0x18], 2` to separate it from its kind-0 twin (0x2D00380). Its primary vtable
    // (0x4209F40, 2 slots; slot 1 = scalar deleting dtor 0x189F330 -> ~CallScope 0x189DFE0) is the lea at +0x84.
    F("ChangeFollower::SystemCallScope::ctor", 0x18A94F0,
      "48 89 4C 24 08 53 57 48 83 EC 38 48 8B D9 33 D2 89 54 24 20 "
      "48 8D 05 ? ? ? ? 48 89 41 10 48 8D 05 ? ? ? ? 48 89 41 08 "
      "48 8D 05 ? ? ? ? 48 89 41 30 48 63 05 ? ? ? ? 48 8D 0D ? ? ? ? "
      "48 89 4C 18 10 48 8D 05 ? ? ? ? 48 89 03 48 8B 43 08 48 63 48 04 "
      "48 8D 05 ? ? ? ? 48 89 44 19 08 48 8D 05 ? ? ? ? 48 89 03 "
      "48 8B 43 10 48 63 48 04 48 8D 05 ? ? ? ? 48 89 44 19 10 "
      "48 8D 05 ? ? ? ? 48 89 03 48 8B 43 10 48 63 48 04 "
      "48 8D 05 ? ? ? ? 48 89 44 19 10 48 C7 43 18 02 00 00 00");
    G("ChangeFollower::SystemCallScope::vftable", 0x4212F80,
      "48 89 4C 24 08 53 57 48 83 EC 38 48 8B D9 33 D2 89 54 24 20 "
      "48 8D 05 ? ? ? ? 48 89 41 10 48 8D 05 ? ? ? ? 48 89 41 08 "
      "48 8D 05 ? ? ? ? 48 89 41 30 48 63 05 ? ? ? ? 48 8D 0D ? ? ? ? "
      "48 89 4C 18 10 48 8D 05 ? ? ? ? 48 89 03 48 8B 43 08 48 63 48 04 "
      "48 8D 05 ? ? ? ? 48 89 44 19 08 48 8D 05 ? ? ? ? 48 89 03 "
      "48 8B 43 10 48 63 48 04 48 8D 05 ? ? ? ? 48 89 44 19 10 "
      "48 8D 05 ? ? ? ? 48 89 03 48 8B 43 10 48 63 48 04 "
      "48 8D 05 ? ? ? ? 48 89 44 19 10 48 C7 43 18 02 00 00 00", 0x84, 3, 7);

    // --- key commands (core, keycmd.cpp) ---
    // GCommandManager* gCommandManager: the static command manager (ctor 0x3679b50 stores it), read by the Key
    // Commands.xml load 0x367b7a0 (`mov r8,[rip+X]; test byte [r8+0x150],1`)
    G("gCommandManager", 0x5981D60, "4C 8B 05 ? ? ? ? 41 F6 80 50 01 00 00 01 0F 84", 0, 3, 7);
    // FDefaultPool* gDefaultPool: postInit 0x1d54e10 passes it to applyAll 0x3a96e70 after "Global Settings"; applyAll runs
    // the post-init list (Key Commands.xml load included) and then sets +0x99
    G("gDefaultPool", 0x59AA100,
      "B2 01 48 8B 0D ? ? ? ? E8 ? ? ? ? 48 8B 07 48 8D 15 ? ? ? ? 48 8B CF FF 90 60 01 00 00 48 8B 0D ? ? ? ? E8 ? ? ? ? 48 8B CF E8",
      0x21, 3, 7);
    // uint8 gPrefsInLocalAppData: Cubase's prefs path (0x3acecb0) uses LocalAppData instead of RoamingAppData when set
    // `cmp byte [rip+X], 0` at its start
    G("gPrefsInLocalAppData", 0x59AC220,
      "C7 44 24 20 00 00 00 00 80 3D ? ? ? ? 00 74 ? 48 8D 15 ? ? ? ? E8 ? ? ? ? BB 02 00 00 00", 8, 2, 7);

    // --- MIDI editors / Cuantify ---
    // PMidiSetup* gMidiSetup (+0xC8 = PLengthSnapValue*, +0xC0 = insertVelocity IntValue*)
    G("gMidiSetup", 0x58FD780,
      "48 83 EC 38 B9 00 02 00 00 E8 ? ? ? ? 48 89 44 24 40 48 85 C0 74 09 48 8B C8 E8 ? ? ? ? 90 48 89 05 ? ? ? ?",
      33, 3, 7);
    // PLengthSnapValue formatting, setter & key-command parser (Length Quantize dropdown)
    F("PLengthSnapValue::toString", 0x2284910,
      "40 57 48 83 EC 20 8B 41 40 48 8B FA");
    F("PLengthSnapValue::setInt", 0x2283BB0,
      "40 53 48 83 EC 20 F7 41 20 00 08 00 00 48 8B D9 75 34");
    F("PLengthSnapValue::fromString", 0x227EEF0,
      "40 55 53 56 57 41 56 48 8B EC 48 83 EC 50 48 8B F1 41 B1 01 41 B8 FF FF FF FF");
    // Length & velocity resolution during MIDI note insertion
    F("PMidiViewer::getInsertLength", 0x21DD880,
      "48 89 5C 24 18 48 89 7C 24 20 F2 0F 11 4C 24 10");
    F("PMidiLengthSnap::resolve", 0x2284230,
      "4C 8B DC 53 55 56 57 48 81 EC B8 00 00 00 41 0F 29 73 C8 41 0F 29 7B B8 45 0F 29 43 A8 45 0F 29 4B 98");
    F("PMidiViewer::getInsertVelocity", 0x21D6350,
      "48 83 EC 28 48 8B 0D ? ? ? ? E8 ? ? ? ? 98");
    // MidiNoteInsertionManipulator (Draw, Select+Alt, double-click, PCurveTool mode 0)
    F("MidiNoteInsertionManipulator::Adapter::run", 0x214E410,
      "40 55 53 56 57 48 8B EC 48 83 EC 48 48 8B F9");
    F("MidiNoteInsertionManipulator::onStart", 0x214EDD0,
      "48 8B C4 48 89 58 20 55 56 57 48 8D 68 A1");
    F("MidiNoteInsertionManipulator::onMove", 0x214DEA0,
      "44 89 44 24 18 48 89 54 24 10 48 89 4C 24 08 55 53 56 41 54");
    F("MidiNoteInsertionManipulator::onDragLength", 0x214F4F0,
      "48 8B C4 48 89 58 10 55 56 57 48 81 EC B0 00 00 00");
    F("MidiNoteInsertionManipulator::insertNote", 0x214DCD0,
      "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 50 0F 29 74 24 40 0F 29 7C 24 30 41 8B D9");
    // Key Editor Paint, Line/Curve family, and Chord tool entry points
    F("PKeyEditViewer::onPaintMove", 0x23FA280,
      "48 8B C4 48 89 58 10 4C 89 40 18 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 B0 48 81 EC 50 01 00 00 "
      "0F 29 70 B8 0F 29 78 A8 44 0F 29 40 98 44 0F 29 48 88 44 0F 29 90 78 FF FF FF 4D 8B F0");
    F("PKeyEditViewer::doCurveManipulation", 0x23F6FC0,
      "48 8B C4 48 89 58 08 48 89 50 10 55 56 57 41 54 41 55 41 56 41 57 48 8D A8 78 FE FF FF");
    F("PChordToolManipulator::run", 0x199C040,
      "48 8B C4 48 89 58 20 55 56 57 41 54 41 55 41 56 41 57 48 8D 68 A1 48 81 EC 90 00 00 00 "
      "0F 29 70 B8 0F 29 78 A8 48 8B F1");
    F("PChordToolManipulator::onDragLength", 0x199B700,
      "40 53 55 56 57 41 56 41 57 48 83 EC 78 0F 29 74 24 60 41 8B E9");
    // PMidiSetup project / Defaults.xml / binary archive persistence
    F("PMidiSetup::writeProject", 0x21B81F0,
      "48 89 5C 24 08 55 56 57 48 83 EC 30 4C 8B CA 48 8B D9");
    F("PMidiSetup::writePrefs", 0x21B7D10,
      "40 53 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 58 0F 29 74 24 40 48 8B EA");
    F("PMidiSetup::write", 0x21AF430,
      "40 53 55 56 57 48 81 EC 28 01 00 00 48 8B DA");
    F("PMidiSetup::readProject", 0x21B7520,
      "40 55 53 57 48 8B EC 48 83 EC 30 33 FF");
    F("PMidiSetup::readPrefs", 0x21B70B0,
      "48 89 5C 24 10 55 56 57 48 8B EC 48 83 EC 70 48 8B F2");
    F("PMidiSetup::read", 0x21B3C70,
      "40 55 53 56 57 41 56 48 8D 6C 24 D0 48 81 EC 30 01 00 00 48 8B DA 48 8B");
    F("PMidiEditSettings::read", 0x21B3960,
      "48 89 5C 24 08 48 89 74 24 20 55 57 41 56 48 8B EC 48 83 EC 60 48 8B DA C7 45 30 00");
    // Undo / Redo scoping and interactive Key / In-Place / List Editor note edit tracking
    F("EditStep::undo", 0x35E6570,
      "40 56 48 83 EC 20 83 79 40 01 48 8B F1 74 08 32 C0 48 83 C4 20 5E C3");
    F("EditStep::redo", 0x35E5E60,
      "40 56 48 83 EC 20 83 79 40 02 48 8B F1 74 08 32 C0 48 83 C4 20 5E C3");
    F("MTimeView::postSelChange", 0x2DF2B40,
      "48 89 5C 24 08 57 48 83 EC 40 48 8B FA 48 8B D9 B2 01 E8 ? ? ? ? 48 8B 07 48 8B CF "
      "FF 90 50 01 00 00 48 8B CB 83 F8 01 0F 85 ? ? ? ? 83 4B 60 08");
    F("GSizeManipulator::endManipulation", 0x368B120,
      "40 53 56 57 41 56 48 81 EC 98 00 00 00 48 8B D9 48 8B 49 20 48 85 C9 74 10");
    F("PDirectSizeEventManipulator::onDirectManipulation", 0x2F28550,
      "48 8B C4 55 53 56 57 41 54 41 55 41 56 41 57 48 8D A8 18 FF FF FF 48 81 EC A8 01 00 00 "
      "0F 29 70 A8 0F 29 78 98 4C 8B F2 48 8B F1 48 8B 59 18");
    F("PTrimTool::applyTrim", 0x2F36560,
      "48 8B C4 48 89 58 20 55 56 57 41 54 41 55 41 56 41 57 48 8D 68 A1 48 81 EC E0 00 00 00 "
      "0F 29 70 B8 0F 29 78 A8 44 0F 29 40 98 4C 8B F1 48 8B 49");
    F("PVelocityManipulator::run", 0x21E4360,
      "40 53 55 56 57 41 56 41 57 48 83 EC 78 0F 29 74 24 60 0F 29 7C 24 50 44 0F 29 44 24 40 "
      "48 8B F9 48 83 B9 D0 00 00 00 00");
    F("PMidiControllerView::onPaintMove", 0x217B130,
      "48 89 5C 24 18 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 20 FF FF FF 48 81 EC E0 01 00 00");
    F("VelocityLane::setNoteVelocity", 0x2181830,
      "48 89 5C 24 10 56 57 41 56 48 83 EC 50 0F 29 74 24 40 0F 29 7C 24 30 0F 28 FB 49 8B D8 "
      "4C 8B F2 48 8B F9 49 83 78 50 00");
    F("PMidiControllerView::doCurveManipulation", 0x2176360,
      "48 8B C4 48 89 58 10 48 89 48 08 55 56 57 41 54 41 55 41 56 41 57 48 8D A8 F8 FD FF FF");
    F("PScaleCurveManipulator::run", 0x2E38C90,
      "48 89 5C 24 18 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 D9 48 81 EC B0 00 00 00 "
      "48 8B F1 48 83 B9 F8 00 00 00 00");
    F("MEventInfoController::update", 0x274D5A0,
      "40 53 55 56 57 41 56 48 83 EC 50 4C 8B F2 48 8B F1 33 C0 48 89 44 24 38");
    F("PListMatrixDef::update", 0x1BA56E0,
      "48 8B C4 44 89 40 18 48 89 50 10 48 89 48 08 55 53 56 57 41 54 41 55 41 56 41 57 "
      "48 8D A8 18 FD FF FF 48 81 EC A8 03 00 00");
    F("MLengthCommand::doIt", 0x2721C60,
      "48 89 5C 24 10 57 48 83 EC 60 0F 29 74 24 50 0F 29 7C 24 40 44 0F 29 44 24 30");
    F("MMidiCVerticalCommand::doIt", 0x22166E0,
      "48 89 5C 24 08 57 48 83 EC 20 48 8B F9 48 8B 49 28 48 8B 01 FF 90 A0 03 00 00");
    // Direct helpers (string assignment, active edit context, linear-timebase conversion)
    F("FString::assign", 0x3B86DB0,
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 41 8B D8 48 8B F2 48 8B F9 48 3B 51 08 0F 84 ? ? ? ?");
    F("MEditContext::getActive", 0x2DA2DC0,
      "40 53 48 83 EC 20 48 8B 41 08 48 8B D9 48 83 C1 08 FF 90 D8 00 00 00 84 C0 75 13");
    F("MEditContext::partToProject", 0x2730F30,
      "40 53 48 83 EC 30 0F 29 74 24 20 48 8B D9 F2 0F 10 B1 80 00 00 00");
    F("MEditContext::projectToPart", 0x2731180,
      "48 89 5C 24 08 57 48 83 EC 30 48 8B F9 0F 29 74 24 20 48 8D 51 58 0F 28 D1");
    // Cuantify v2: hover ghost
    // Mouse hover / leave / down of the shared PMidiViewer slots (Key Editor, In-Place Editor, Drum, List)
    F("PMidiViewer::onMouseMove", 0x21D9C10,
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B D9 48 8B FA 48 8B 89 58 04 00 00");
    F("PMidiViewer::onMouseLeave", 0x21D9AD0,
      "48 89 5C 24 08 57 48 83 EC 20 48 8B D9 E8 ? ? ? ? 48 8B 03 48 8B CB FF 90 A8 03 00 00");
    F("PMidiViewer::onMouseDown", 0x21D9A70,
      "48 89 5C 24 08 57 48 83 EC 20 48 8B D9 48 8B FA 48 8B 89 58 04 00 00 48 85 C9 74 25");
    // Every GViewer tool switch (view-own or inherited tool); void setTool(viewer, GTool*)
    F("GViewer::setTool", 0x3657EE0, "40 53 55 41 56 48 83 EC 20 48 8B 01 48 8B D9");
    F("PKeyEditViewer::dtor", 0x23F51B0, "48 89 5C 24 18 48 89 4C 24 08 55 56 57 48 83 EC 20 8B F2");
    // void drawEvents(viewer, GTK::PortDevice*, const int32 dirty[4]): runs after the real notes, before playhead
    F("PKeyEditViewer::drawEvents", 0x23F81A0, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 41 0F 10 00");
    // void Binding::IntValue::setInt(this, int32): the single write path of the toolbar Insert Velocity box
    F("Binding::IntValue::setInt", 0x2DF1300, "40 53 48 83 EC 20 48 8B 01 48 8B D9 FF 90 08 01 00 00 39 43 40 74 17");
    // Pixel <-> project time of a MTimeView (MTimePos: double value at +0x10)
    F("MTimeScale::pixelToTime", 0x2E4D830,
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 50 49 8B F0 48 8B D9 66 0F 6E D2");
    F("MTimeScale::timeToPixel", 0x2E52CB0, "40 53 48 83 EC 20 49 8B D8 4C 8D 44 24 40");
    F("MTimePos::ctor", 0x2B282A0,
      "48 89 4C 24 08 48 8D 05 ? ? ? ? 48 89 01 C7 41 08 01 00 00 00 48 8D 05 ? ? ? ? 48 89 01 "
      "48 8D 05 ? ? ? ? 48 89 01 48 C7 41 10 00 00 00 00 C7 41 18 01 00 00 00");
    F("MTimePos::dtor", 0x2B285E0, "48 89 4C 24 08 53 48 83 EC 20 48 8B D9 48 8D 05 ? ? ? ? 48 89 01 8B 41 18");
    // const UColor* getEventColor(viewer, MMidiNote*, MEditContext*): Cubase's note colour for every Event Color mode
    F("PMidiViewer::getEventColor", 0x21D56C0,
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 49 8B F8 48 8B F2 48 8B D9 44 8B 0D ? ? ? ?");
    // MMidiNote* ctor(mem 0x108 bytes, int16 pitch, uint8 velocity)
    F("MMidiNote::ctor", 0x2246080,
      "48 89 5C 24 10 48 89 4C 24 08 56 57 41 56 48 83 EC 20 41 8B F0 8B FA 4C 8B F1 E8 ? ? ? ? 90 48 8D 05 ? ? ? ?");
    // GTK drawing primitives used by Cubase's own note painter (KeyAndDrumViewerEventImage)
    F("GTK::Brush::ctor", 0x38FB520, "40 53 48 83 EC 20 48 8B 02 48 8B D9 48 89 01 45 84 C0");
    F("GTK::Pen::ctor", 0x38FB5F0, "48 89 4C 24 08 53 48 83 EC 20 48 8B D9 48 8B 02 48 89 01 44 89 41 08");
    // void fillRect / frameRect(PortDevice + 0x88, const int32 rect[4])
    F("GTK::PortDevice::fillRect", 0x38FC670,
      "4C 8B 41 A8 49 8B 40 08 49 83 C0 08 48 63 48 08 49 03 C8 48 8B 01 48 FF 60 30");
    F("GTK::PortDevice::frameRect", 0x38FC360,
      "4C 8B 41 A8 49 8B 40 08 49 83 C0 08 48 63 48 08 49 03 C8 48 8B 01 48 FF 60 28");
    // clip rectangle of the same drawing subobject (read / intersect-and-set); Cubase's note border paint saves and restores it
    F("GTK::PortDevice::getClip", 0x38FC3D0,
      "4C 8B 41 A8 49 8B 40 08 49 83 C0 08 48 63 48 08 49 03 C8 48 8B 01 48 FF A0 F0 00 00 00");
    F("GTK::PortDevice::setClip", 0x38FC740,
      "48 8B C4 48 83 EC 38 0F 10 02 4C 8B D1 0F 11 40 E8 8B 50 F0 44 8B 40 EC 66 41 0F 7E C1 44 3B 49 C8 44 0F 4C 49 C8 44 3B");
    // uint8 gTransposeDisplayFlag (bit 0): "transpose display" global read by the viewer adapter (0x2164060)
    G("gTransposeDisplayFlag", 0x59597E0,
      "48 8B 41 08 F7 40 60 00 00 20 00 75 ? F6 05 ? ? ? ? 01 75 ? 32 C0 C3", 13, 2, 7);
    // Cuantify v3: Shift pitch lock
    // int32 computePitch(state, int32 mouseY, double projTime): the stored pitch a click gives the anchor (callers: onStart, onMove Alt branch)
    F("MidiNoteInsertionManipulator::computePitch", 0x214E8B0,
      "48 89 5C 24 08 57 48 83 EC 60 0F 29 74 24 50 0F 28 F2 48 8B F9");
    // GViewer::onKeyDown / onKeyUp(view, const int16 keyEvent[2]): Shift (VKEY 0x36) press / release re-evaluates the hover ghost
    F("GViewer::onKeyDown", 0x3657310, "48 89 74 24 18 57 48 83 EC 30 66 83 3A 00");
    F("GViewer::onKeyUp", 0x3657410, "40 53 48 83 EC 30 66 83 3A 00 4C 8B C2");

    // --- Pattern Editor / Currentern (long patterns, selection, paint/playback, follows-event) ---
    F("PatternEditorModel::setNrOfSteps", 0x34F2C80, "48 89 5C 24 08 48 89 74 24 10 44 89 44 24 18 55");
    F("PatternEditorModel::setLaneNrOfSteps", 0x34F2EC0, "48 89 5C 24 08 48 89 74 24 10 44 89 4C 24 20 55");
    F("PatternEdits::createSetNrOfStepsCommand", 0x34E85B0, "40 53 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 68 4D 8B F1 45 8B E8");
    F("SetNrOfStepsCommand::ctor", 0x34D5980, "48 89 4C 24 08 53 56 57 41 56 48 83 EC 28 41 8B D9 41 8B F8");
    F("PatternEdits::createSetStepResolutionCommand", 0x34E9090, "48 8B C4 48 89 58 20 44 89 40 18 89 50 10 48 89 48 08");
    F("Pattern::doubleLength", 0x34F6080, "48 89 5C 24 20 55 56 57 41 56 41 57 48 83 EC 30 4C 8B 41 08");
    F("Pattern::canDoubleLength", 0x34F8890, "48 89 5C 24 08 8B 81 90 00 00 00");
    F("AutoLane::doubleResolution", 0x34F62B0, "40 53 55 56 57 41 56 48 83 EC 50 0F 29 74 24 40 0F 28 F1");
    F("StepLane::doubleResolution", 0x34F6510, "48 89 5C 24 18 89 54 24 10 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 60");
    F("Pattern::doubleResolution", 0x34F6740, "48 89 5C 24 08 57 48 83 EC 20 8B 81 90 00 00 00 48 8B F9 B9 80 00 00 00");
    F("StepLane::canDoubleResolution", 0x34F8980, "48 8B 51 08 48 B8 67 66 66 66 66 66 66 66 48 2B 11 48 F7 EA 48 C1 FA 05 48 8B C2 48 C1 E8 3F");
    F("Pattern::canDoubleResolution", 0x34F89D0, "40 53 56 57 8B 81 94 00 00 00");
    F("BeatDesigner::importPatternBank", 0x26F4370, "48 89 4C 24 08 53 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 38 0F 29 74 24 20 48 8B D9");
    F("PatternEditorController::initValues", 0x3507650, "40 55 53 56 57 41 54 41 56 41 57 48 8D 6C 24 D9 48 81 EC B0 00 00 00 4C 8B F1");
    F("PatternEditorController::update", 0x350A000, "40 55 53 56 57 41 56 41 57 48 8B EC 48 83 EC 58 48 8B F1 45 33 FF 44 89 7D C8 48 85 C9");
    F("PatternEditorController::dtorImpl", 0x35030A0, "48 89 4C 24 08 53 55 56 57 41 54 41 56 41 57 48 83 EC 40 48 8B F9");
    F("PatternEditorLaneController::initValues", 0x3526FF0, "40 53 55 56 57 48 83 EC 68 48 8B F1 33 DB");
    F("PatternEditorLaneController::update", 0x35288E0, "40 53 55 56 57 41 56 48 83 EC 50 0F 29 74 24 40 48 8B F9 48 8B 49 30");
    F("PatternEditorLaneController::dtorImpl", 0x3524F00, "48 89 4C 24 08 53 55 56 57 48 83 EC 38 48 8B F9 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 41 10 48 8D 05 ? ? ? ? 48 89 41 18 48 8D 05 ? ? ? ? 48 89 41 28");
    F("UValueContainer::getValueByTag", 0x364CCE0, "48 83 EC 28 E8 ? ? ? ? 48 85 C0 74 08 48 8B 00");
    F("StepSelection::selectStep", 0x3519260, "40 53 55 56 41 54 41 56 41 57 48 83 EC 48 45 8B E0");
    F("StepSelection::deselectStep", 0x3518690, "48 89 74 24 08 57 48 83 EC 30");
    F("StepSelection::isStepSelected", 0x35190D0, "48 83 EC 28 4C 8B 09 4D 8B D1 49 8B 41 08 44 0F B6 58 19 45 84 DB 75 1F");
    F("StepSelection::hasSelectedInLane", 0x3519030, "48 83 EC 28 4C 8B 01 4D 8B C8 49 8B 40 08 44 0F B6 50 19 45 84 D2 75 1F");
    F("StepSelection::getSelectionEnd", 0x3518910, "40 53 56 41 54 41 56 41 57 48 83 EC 40");
    F("StepSelection::getSelectionStart", 0x3518C10, "4C 89 4C 24 20 4C 89 44 24 18 48 89 4C 24 08 53 56 57 41 55");
    F("StepSelection::nudgeSelection", 0x3519860, "48 89 5C 24 18 48 89 54 24 10 48 89 4C 24 08 55 56 57 41 54 41 55 41 56 41 57 48 8B EC 48 83 EC 60 41 0F B6 D8");
    F("StepSelection::shiftSelectionDown", 0x3519B20, "48 8B C4 48 89 58 10 4C 89 40 18 48 89 48 08 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 60");
    F("StepSelection::clear", 0x230CCA0, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 39 48 8B F1 48 8B 5F 08 80 7B 19 00 75 26 90 4C 8B 43 10 48 8B D6 48 8B CE E8 ? ? ? ? 48 8B CB BA 38 00 00 00");
    C("StepSelection::copyAssign", 0x2CF3090, "E8 ? ? ? ? 48 8D 55 10 48 8D 4E 10", 0);
    F("Cubase::operatorNew", 0x3BA2FD4, "40 53 48 83 EC 20 48 8B D9 EB 0F");
    F("Pattern::getLaneCount", 0x34F7670, "48 8B C1 48 8B 49 10 48 2B 48 08");
    F("Pattern::getLaneNrOfSteps", 0x34F75D0, "48 63 C2 48 8D 14 40 48 8B 41 08 48 C1 E2 05 48 8B 4C 02 08");
    F("Pattern::getStepLane", 0x34F7160, "48 63 C2 48 8D 04 40 48 C1 E0 05 48 03 41 08");
    F("Pattern::getStep", 0x34F77C0, "48 63 C2 48 8B 51 08 4C 8D 0C 40");
    F("StepLane::getStep", 0x34F77B0, "48 63 C2 48 8D 04 80 48 C1 E0 04 48 03 01");
    F("Step::isActive", 0x28781A0, "0F B6 01 C3 CC CC CC CC CC CC");
    F("TieView::ctor", 0x34F4700, "48 89 11 48 8B C1 44 89 41 08 C3");
    F("TieView::isTied", 0x34F8E70, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 63 41 08");
    F("TieView::isTieInterior", 0x34F8E30, "48 63 41 08 4C 8D 0C 40 48 8B 01 49 C1 E1 05 4C 8B 40 08 48 63 C2 48 8D 0C 80 4B 8B 04 01 48 03 C9 83 7C C8 3C 00");
    F("TieView::getTieStart", 0x34F6FB0, "48 63 41 08 4C 63 CA 48 8D 14 40 48 8B 01 48 C1 E2 05 4B 8D 0C 89 48 03 C9 48 03 50 08 4C 8B 02");
    F("TieView::getTieEnd", 0x34F7190, "40 53 48 83 EC 20 48 63 41 08 48 8D 1C 40");
    F("PatternEditorModel::getActivePattern", 0x34F14C0, "4C 63 49 70 4C 8D 41 10 45 85 C9");
    F("PatternPlayback::stepLoop", 0x34FB050, "48 8B C4 53 55 56 57 41 54 41 55 41 56 41 57 48 81 EC 08 01 00 00 F2 0F 10 01");
    F("PatternPlayback::emitStep", 0x34FB420, "40 55 53 56 41 55 48 8D 6C 24 C9");
    F("Pattern::getStepInfoForPlayback", 0x34F7A70, "40 53 55 56 57 41 54 41 56 48 83 EC 48 33 C0");
    F("Pattern::getStepUnswungPos", 0x34F7BD0, "40 53 48 83 EC 20 41 8B D8 E8 ? ? ? ? 66 0F 6E CB");
    F("Pattern::getAutoActualPos", 0x34F6D00, "48 89 74 24 10 57 48 83 EC 20 8B FA 48 8B F1 45 85 C9");
    F("Pattern::getAutoUnswungPos", 0x34F6E00, "48 83 EC 38 0F 29 74 24 20 66 0F 6E F2");
    F("Pattern::getCCActualPos", 0x34F76C0, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 8B B9 94 00 00 00");
    F("Pattern::getCCUnswungPos", 0x34F7760, "40 53 48 83 EC 20 8B 89 94 00 00 00");
    F("AutoCCLane::getStep", 0x34F76B0, "48 63 C2 48 C1 E0 04 48 03 01");
    F("StepsViewRenderer::draw", 0x3534F50, "48 8B C4 55 53 56 57 41 54 41 55 41 56 41 57 48 8D A8 98 FE FF FF 48 81 EC 28 02 00 00 0F 29 70 A8 0F 29 78 98 44 0F 29 40 88 44 0F 29 88 78 FF FF FF 44 0F 29 90 68 FF FF FF 44 0F 29 98 58 FF FF FF 48 8B F9");
    F("StepsViewRenderer::initColors", 0x35377B0, "48 89 5C 24 08 48 89 7C 24 10 55 48 8B EC 48 83 EC 40 48 8B D9 BA 0A 00 00 00");
    F("StepsView::getStepRect", 0x3536C10, "40 53 55 56 57 41 56 41 57 48 83 EC 48 48 8B 41 58");
    F("StepsViewRenderer::drawTieDividers", 0x35369A0, "48 89 5C 24 18 48 89 54 24 10 55 56 57 41 54 41 55 41 56 41 57 48 8B EC 48 83 EC 50 41 8B F9");
    F("StepsViewRenderer::drawProbability", 0x35365A0, "40 55 53 56 57 48 8D 6C 24 C1 48 81 EC A8 00 00 00 48 8B DA 48 8B F1");
    F("StepsViewRenderer::drawOffset", 0x3536410, "40 55 53 56 57 41 56 41 57 48 8D 6C 24 D9 48 81 EC E8 00 00 00");
    F("StepsViewRenderer::drawRepeats", 0x3536700, "40 55 53 56 57 41 56 41 57 48 8D 6C 24 D1 48 81 EC 88 00 00 00 0F 29 74 24 70 41 0F B6 D9");
    F("StepsViewRenderer::drawPlayhead", 0x3535C80, "40 53 55 56 57 41 56 48 81 EC A0 00 00 00 41 0F B6 E9");
    F("StepsViewRenderer::drawMidiStepInput", 0x3535E30, "40 55 53 56 57 48 8D 6C 24 C9 48 81 EC C8 00 00 00");
    F("PropertyViewRenderer::draw", 0x3538580, "48 8B C4 55 53 56 57 41 54 41 55 41 56 41 57 48 8D 68 B8 48 81 EC 08 01 00 00 0F 29 70 A8 0F 29 78 98 44 0F 29 40 88 4C 8B FA");
    F("PropertyViewRenderer::drawLabelString", 0x3538CB0, "48 89 5C 24 10 48 89 74 24 18 55 57 41 56 48 8D 6C 24 B9 48 81 EC F0 00 00 00 48 8B F9");
    F("PropertyView::getStepRectSimple", 0x35391B0, "48 89 6C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 48 83 EC 30 48 8B E9");
    F("PropertyView::getStepRectTied", 0x35392B0, "40 53 56 41 56 41 57 48 83 EC 58");
    F("PatternEditorUIModel::visibleLaneCount", 0x3511830, "48 8B 41 58 48 2B 41 50 48 C1 F8 02");
    F("PatternEditorUIModel::rowToLane", 0x3511780, "85 D2 78 1B 4C 8B 41 50 48 8B 41 58");
    F("PatternEditorUIModel::isLaneMutedOrDim", 0x3512650, "48 83 C1 30 3B 51 08 72 03 32 C0");
    F("PatternEditorUIModel::getActiveStepProp", 0x35119C0, "48 8B 91 90 00 00 00 48 8B 89 98 00 00 00");
    F("PatternEditorUIModel::getActiveProp", 0x3511990, "4C 8B 81 90 00 00 00 48 8B 81 98 00 00 00");
    F("PatternEditorUIModel::getSelectedLane", 0x3511930, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 33 DB 48 8B F9 39 59 38 76 1D");
    F("PatternEditorGeom::getLaneMetrics", 0x353C040, "40 53 55 56 57 41 56 48 83 EC 50 4C 8B F1 49 8B F1");
    F("PatternEditorGeom::getLaneYBounds", 0x353C560, "8B C2 0F AF 05 ? ? ? ? FF C0");
    F("PatternEditorGeom::isStepAtPlayhead", 0x353C580, "40 53 55 56 57 48 83 EC 38 41 8B F9 41 8B D8");
    F("PatternEditorGeom::isDrawableStepHead", 0x353C6E0, "48 89 5C 24 08 57 48 83 EC 30 41 8B D8");
    F("PatternEditorGeom::isWrapTieRight", 0x353C5F0, "40 53 55 56 57 41 56 48 83 EC 30 41 8B E8 8B FA");
    F("PatternEditorGeom::isWrapTieLeft", 0x353C670, "48 89 5C 24 08 57 48 83 EC 30 41 8B F8 44 8B C2");
    F("PatternEditorGeom::drawWrapRightTri", 0x353BBD0, "48 8B C4 48 89 58 10 48 89 70 18 55 57 41 56 48 8D 68 A1 48 81 EC F0 00 00 00 0F 29 70 D8 0F 29 78 C8 44 0F 29 40 B8");
    F("PatternEditorGeom::drawWrapLeftTri", 0x353BDB0, "48 8B C4 55 53 56 57 41 55 41 56");
    F("Pattern::getLaneStepResolution", 0x34F7BF0, "48 63 C2 48 8D 14 40 48 8B 41 08 48 C1 E2 05 8B 44 02 30");
    F("Pattern::isTripletResolution", 0x34F8E60, "8D 41 FA 83 F8 05 0F 96 C0 C3");
    F("Pattern::findActiveLaneAtStep", 0x34F7530, "83 39 01 4C 63 D2 75 52 4C 8B 49 08");
    F("PlayheadState::getGlobalStep", 0x16697B0, "8B 41 18 C3 CC CC CC CC CC CC CC CC CC CC CC CC");
    F("PlayheadState::getLaneStep", 0x3536BB0, "85 D2 78 1A 4C 8B 01 48 8B 49 08");
    F("URect::intersects", 0x3B95C00, "48 89 5C 24 08 44 8B 02 44 8B 52 08");
    F("URect::isEmpty", 0x3B959F0, "8B 01 39 41 08 7E 0A 8B 41 04");
    F("URect::insetUniform", 0x3B959A0, "01 51 04 48 8B C1 01 11 29 51 0C");
    F("URect::insetEdges", 0x3B959D0, "8B 44 24 28 29 41 0C 48 8B C1");
    F("UView::getBounds", 0x35D5790, "48 8B 41 30 48 05 F0 01 00 00");
    F("DrawDevice::makeBrush", 0x38FB520, "40 53 48 83 EC 20 48 8B 02 48 8B D9 48 89 01 45 84 C0");
    F("DrawDevice::makePen", 0x38FB5F0, "48 89 4C 24 08 53 48 83 EC 20 48 8B D9 48 8B 02 48 89 01 44 89 41 08");
    F("DrawDevice::fillRect", 0x38FC6A0, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B D9 41 8B F8 48 81 C1 78 FF FF FF");
    F("DrawDevice::strokeRect", 0x38FC390, "4C 8B 49 A8 49 8B 41 08 49 83 C1 08 48 63 48 08 49 03 C9 48 8B 01 48 FF 60 38");
    F("DrawDevice::moveTo", 0x38FC5E0, "4C 8B 41 A8 49 8B 40 08 49 83 C0 08 48 63 48 08 49 03 C8 48 8B 01 48 FF 60 08");
    F("DrawDevice::lineTo", 0x38FC580, "4C 8B 41 A8 49 8B 40 08 49 83 C0 08 48 63 48 08 49 03 C8 48 8B 01 48 FF 20");
    F("DrawDevice::setFont", 0x38FC7D0, "4C 8B 41 A8 49 8B 40 08 49 83 C0 08 48 63 48 08 49 03 C8 48 8B 01 48 FF A0 A8 00 00 00");
    F("DrawDevice::measureText", 0x38FD7B0, "48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B F9 E8 ? ? ? ? 48 85 C0 74 39");
    F("DrawDevice::drawText", 0x38FC110, "4C 8B 51 A8 49 8B 42 08 49 83 C2 08 48 63 48 08 49 03 CA 4C 8B 11 49 FF A2 C0 00 00 00");
    F("DrawDevice::destroyFont", 0x38FD310, "48 89 4C 24 08 53 48 83 EC 20 48 8B D9 48 8B 49 30 48 85 C9 74 0E 48 8B 01 FF 50 10 48 C7 43 30 00 00 00 00 48 8D 4B 18");
    F("DrawDevice::makeColor", 0x38F9930, "33 C0 4C 8D 05 ? ? ? ? 4C 8B C9");
    C("UBrush::ctorColor", 0x35B1960, "E8 ? ? ? ? 90 45 33 C0 BA 05 00 00 00", 0);
    C("UBrush::ctorTheme", 0x35B19B0, "E8 ? ? ? ? 90 48 8B 03 4C 8B 80 98 00 00 00", 0);
    F("UBrush::dtor", 0x35B1A50, "48 89 4C 24 08 48 83 EC 28 48 8D 05 ? ? ? ? 48 89 01 48 83 C4 28 E9 ? ? ? ? CC CC CC CC 40 53 48 83 EC 20 B9 20 00 00 00");
    C("UPen::ctor", 0x359D630, "E8 ? ? ? ? 90 48 8B 56 30 48 8B 42 08 48 63 48 08 48 83 C2 08 48 03 CA 48 8B 01 48 8D 55 A0", 0);
    F("UPen::dtor", 0x359D790, "48 89 4C 24 08 53 48 83 EC 20 48 8B D9 48 8D 05 ? ? ? ? 48 89 01 48 83 C1 10 48 89 4C 24 38 48 83 C1 10");
    F("UPen::destroySimple", 0x1C6BFC0, "48 8B 49 08 48 85 C9 74 0A BA 80 00 00 00");
    F("UFont::ctor", 0x35B1480, "48 89 4C 24 08 53 48 83 EC 20 48 8B D9 48 8D 05 ? ? ? ? 48 89 01 C7 41 08 01 00 00 00 48 8D 05 ? ? ? ? 48 89 01 48 83 C2 10");
    F("FObject::copyBase", 0x3A8DBD0, "48 89 4C 24 08 48 8D 05 ? ? ? ? 48 89 01 C7 41 08 01 00 00 00 48 8D 05 ? ? ? ? 48 89 01 48 8B C1");
    F("UColorObj::dtor", 0x3B918B0, "48 8D 05 ? ? ? ? 48 89 01 C3 CC CC CC CC CC 4C 8B C9");
    F("GUndoManager::addDoneAction", 0x38BDD30, "48 89 5C 24 08 55 56 57 41 56 41 57 48 83 EC 60 48 8B F2");
    F("MSizeCommand::doUndo", 0x2721C60, "48 89 5C 24 10 57 48 83 EC 60 0F 29 74 24 50 0F 29 7C 24 40 44 0F 29 44 24 30");
    F("MEvent::getTrack", 0x274E8A0, "48 89 5C 24 08 57 48 83 EC 20 33 FF 48 8B D9 48 85 C9");
    F("CmDLinkedList::iterNext", 0x3A8FF30, "48 8B D1 48 8B 49 10 48 85 C9 75 03 33 C0 C3 48 8B 41 08 48 8B 09");
    F("PatternEditorModel::getPatternCount", 0x34F1760, "4C 8B 41 18 48 B8 23 68 38 A9 FB F2 D8 8A 4C 2B 41 10 49 F7 E8 49 03 D0 48 C1 FA 08 48 8B C2 48 C1 E8 3F 48 03 C2");
    F("PatternEditorModel::getPatternByNr", 0x34F1790, "4C 63 CA 4C 8D 41 10 85 D2 78 38");
    F("PatternEditorModel::getAutoLaneBoundStepLane", 0x34F19A0, "40 53 48 83 EC 20 44 8B DA 4C 8B D1 45 85 C0 78 6A 48 8B 59 40 48 B8 67 66 66 66 66 66 66 66");
    // stepResToPPQ: the jump-table displacement is wildcarded; the case-0 body makes the pattern unique
    F("Pattern::stepResToPPQ", 0x34F7D50,
      "83 F9 11 0F 87 ? ? ? ? 48 63 C1 48 8D 15 ? ? ? ? 8B 8C 82 ? ? ? ? 48 03 CA FF E1 F2 0F 10 05 ? ? ? ? C3");
    F("Pattern::copyCtor", 0x26E8230, "48 89 4C 24 08 53 55 56 57 41 54 41 56 41 57 48 83 EC 40 48 8B F2 4C 8B F1 8B 02");
    F("Pattern::defaultCtor", 0x34F4A80, "4C 8B DC 49 89 4B 08 53 57 48 83 EC 78");
    F("Pattern::dtor", 0x34F4C40, "48 8B C4 48 89 48 08 53 57 48 83 EC 68 48 8B F9 48 8D 99 A0 01 00 00");
    F("StepLane::resize", 0x34F9490, "48 8B C4 55 53 41 56 48 8D 68 A1 48 81 EC B0 00 00 00");
    F("AutoCCLane::resize", 0x34FABF0, "48 89 5C 24 08 57 48 83 EC 30 48 8B 59 08");
    F("Pattern::velIntToDouble", 0x3976540, "0F B6 C2 80 FA 40 77 18 66 0F 6E C0");
    F("PatternCommand::baseCtor", 0x34D51E0, "48 89 5C 24 10 48 89 74 24 18 48 89 4C 24 08 57 48 83 EC 20 49 8B F8 48 8B DA 48 8B F1 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 48 89 06 48 8D 05 ? ? ? ? 48 89 46 10 48 89 5E 20 48 8D 4E 28");
    F("Pattern::resizeLaneRepairTies", 0x34F96E0, "4C 8B DC 49 89 5B 20 55 56 57 41 55 41 57 48 81 EC B0 00 00 00");
    F("MSwitchPatternCommand::ctor", 0x26F6B60, "48 89 4C 24 08 53 55 56 57 48 83 EC 28 41 8B E9 49 8B F8 48 8B DA 48 8B F1 B2 01 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 48 89 06 48 8D 05 ? ? ? ? 48 89 46 10 48 89 5E 28 48 89 7E 30 89 6E 38 48 8B C6 48 83 C4 28 5F 5E 5D 5B C3 CC CC CC 40 53 48 83 EC 20 B9 40 00 00 00");
    F("GCommand::perform", 0x35E5D80, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 32 DB");
    F("GAction::addCommand", 0x35E4DE0, "40 53 55 56 57 48 83 EC 28 41 0F B6 E8 48 8B DA 48 8B F1");
    // Currentern in-place Alt trigger (an edge size drag released without a length change records no undo action).
    // GSizeManipulator::endManipulation (above) returns early when the old and new size rects are equal;
    // PSizeEventManipulator::manipulate (vslot 25) is the Project window's event size drag loop, used to tell it from
    // the other GSizeManipulators.
    F("PSizeEventManipulator::manipulate", 0x2F26F80, "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 18 FF FF FF 48 81 EC E8 01 00 00 0F 29 B4 24 D0 01 00 00 48 8B F1");
    // GAction::ctor(this, const char* category, const char* name): "Edit" / "Size" is what endManipulation's action uses.
    F("GAction::ctor", 0x35E4690, "48 89 5C 24 10 48 89 6C 24 18 48 89 4C 24 08 56 57 41 56 48 83 EC 40 49 8B F8");
    // TrackViewList::getDocContext(list+0x138) is the context the size action uses (ctx+0x178 -> +0xC0 = the
    // document's undo manager).
    F("TrackViewList::getDocContext", 0x2DA32E0, "40 53 48 83 EC 20 48 8B 41 08 48 8B D9 48 83 C1 08 FF 90 D8 00 00 00 84 C0 75 21");
    // Currentern drag tip: PSizingStringFeedback::getString (vslot 2) builds the "position (label: length)" text next to
    // the cursor while an event edge is dragged.
    F("PSizingStringFeedback::getString", 0x2F25EE0, "40 55 53 56 57 41 54 41 56 41 57 48 8D AC 24 A0 FE FF FF 48 81 EC 60 02 00 00 4D 8B F9");
    // Currentern 0.3.0 highlight: MEventViewer::drawEvent(viewer, MEvent*, MEditContext*, GTK::PortDevice*, const int32 rect[4],
    // dirty info, ...) paints one event of a Project window track view (vslot 227, shared with the other event viewers);
    // PSizeEventManipulator's deleting destructor (vslot 4) runs after every size drag, released or cancelled.
    F("MEventViewer::drawEvent", 0x2DE40B0, "40 55 53 56 57 41 54 41 56 41 57 48 8D 6C 24 F1 48 81 EC C0 00 00 00");
    // void UView::invalidRect(view, const int32 rect[4]) (vslot 33): marks the rect for repaint.
    F("UView::invalidRect", 0x35D7020, "48 83 EC 48 44 8B 02 8B 42 08");
    F("PSizeEventManipulator::dtor", 0x2F249E0, "48 89 5C 24 10 48 89 4C 24 08 57 48 83 EC 20 8B DA 48 8B F9 48 8D 05 ? ? ? ? 48 89 01 48 81 C1 80 01 00 00");
    F("PatternDefaultsCache::instance", 0x3515840, "48 89 5C 24 10 57 48 83 EC 30 33 DB 89 5C 24 20 48 8B 05 ? ? ? ?");
    G("UBrush::vftable", 0x41A3318, "48 8D 05 ? ? ? ? 48 89 45 90 88 5C 24 20", 0, 3, 7);
    G("gFontManager", 0x597F6F8, "48 8B 0D ? ? ? ? 48 8B 01 BA 05 00 00 00 FF 90 E8 00 00 00 48 8B D0 48 8D 4D 40", 0, 3, 7);
    G("ReplaceExistingPatternCommand::vftable0", 0x46E0228, "48 8D 05 ? ? ? ? 48 89 06 48 8D 05 ? ? ? ? 48 89 46 10 48 8D 4E 58", 0, 3, 7);
    G("ReplaceExistingPatternCommand::vftable16", 0x46E0330, "48 8D 05 ? ? ? ? 48 89 46 10 48 8D 4E 58", 0, 3, 7);
    G("AppendExistingPatternCommand::vftable0", 0x46E03A0, "48 8D 05 ? ? ? ? 48 89 07 48 8D 05 ? ? ? ? 48 89 47 10 48 8D 05 ? ? ? ? 48 89 07 48 8D 05 ? ? ? ? 48 89 47 10 48 8D 4F 58 49 8B D7 E8", 21, 3, 7);
    G("AppendExistingPatternCommand::vftable16", 0x46E04A8, "48 8D 05 ? ? ? ? 48 89 07 48 8D 05 ? ? ? ? 48 89 47 10 48 8D 05 ? ? ? ? 48 89 07 48 8D 05 ? ? ? ? 48 89 47 10 48 8D 4F 58 49 8B D7 E8", 31, 3, 7);

    // --- Colour palette, Colorize / track / event / Add Track popups & embedded picker ---
    // UColorSet* projectSet(MRoot*): get-or-create project 'EvCo' palette; accessor init ColorSetAccessor::instance()
    F("ColorSet::projectSet", 0x2E62410, "48 89 5C 24 18 55 56 57 48 83 EC 30 48 8B F1 48 85 C9");
    C("ColorSetAccessor::instance", 0x2E62D10, "E8 ? ? ? ? 48 8B 0D ? ? ? ? E8 ? ? ? ? 48 8B C8 E8 ? ? ? ? 48 8B F8", 0);
    // UColorSet mutations & queries: addColor takes UColor*; indexOf / getColor / setColor take 8-byte GTK::Color (UColor+0x10);
    // names are char16_t* (getName returns FString*). UColorObj::dtor (0x3B89B20) and Cubase::operatorNew (0x3B9B244) exist above.
    F("UColorSet::addColor", 0x36FBC70, "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 E1 48 81 EC 88 00 00 00 45 8B F1");
    F("UColorSet::indexOf",  0x36FC690, "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B 41 18 48 8D 79 18");
    F("UColorSet::getColor", 0x36FC770, "48 89 5C 24 08 48 89 74 24 18 57 48 83 EC 20 48 8B F9 41 8B F0 48 8B CA");
    F("UColorSet::getName",  0x36FC5C0,
      "48 89 5C 24 08 57 48 83 EC 20 8B DA 48 8B F9 44 8B 05 ? ? ? ? 65 48 8B 04 25 58 00 00 00 B9 30 01 00 00 "
      "4A 8B 04 C0 8B 04 01 39 05 ? ? ? ? 7F 3B");
    F("UColorSet::removeAt", 0x36FCD80, "48 89 5C 24 08 57 48 83 EC 20 48 8B 41 58 48 8B F9 48 83 C1 58 8B DA");
    F("UColorSet::setColor", 0x36FD060, "85 D2 0F 88 ? ? ? ? 48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20");
    F("UColorSet::setName",  0x36FD110, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 40 49 8B F0 48 63 FA");
    // UColor* ctorArgb(void* mem /*0x18*/, uint32_t argb): twin of UBrush::ctorColor, resolved via call site
    C("UColor::ctorArgb",    0x3593BC0, "BA 10 11 0A FF 48 8D 0D ? ? ? ? E8 ? ? ? ?", 12);
    // Entry 1 swatch apply (ApplyColorFromColorSetPopupController*, int index) & Settings colour-set page refresh
    // (RTTI ".?AVColorSetPreferenceController@ColorSetPreference@Project@Steinberg@@")
    F("ApplyColorPopup::applyIndex", 0x2E5E490, "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 48 63 FA");
    F("ColorSetPreferenceController::refresh", 0x2E66270, "40 57 48 83 EC 20 48 8B F9 48 81 C1 18 01 00 00");
    // Start colour, entries 2-4, and palette remap/delete helpers (T3 / T3b):
    // Four-entry primary vtables (ictrl - 0x10; resolved via H->vtable):
    //   .?AVApplyColorFromColorSetPopupController@Coloring@Steinberg@@ (0x45B1BF0)
    //   .?AVMTrackEventColorController@Steinberg@@                     (0x4477D28)
    //   .?AVMEventColorController@Steinberg@@                          (0x4477B30)
    //   .?AVSelectColorFromColorSetPopupController@Coloring@Steinberg@@(0x45B38A0)
    C("MEvent::getColorIndex", 0x27495F0, "E8 ? ? ? ? 84 C0 74 27 E8 ? ? ? ? 4C 8B 00", 0);
    F("MTrackEvent::fromList", 0x2733080, "48 8B 41 58 48 83 C1 58 48 FF A0 08 01 00 00");
    F("MEventColorControllerBase::getResolvedColor", 0x2784DD0, "48 89 5C 24 10 57 48 83 EC 20 48 8B F9 48 8B DA 48 8B 89 08 01 00 00");
    F("MColorCommand::create", 0x1D0BDD0, "48 89 5C 24 18 48 89 4C 24 08 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 30 4D 8B E1 45 8B F8");
    F("MCommand::pushToHistory", 0x2724BC0, "48 89 5C 24 08 48 89 6C 24 10 56 57 41 56 48 83 EC 20 49 8B F8 4C 8B F2 48 8B E9");
    C("MEventColoringTransformerTraversal::ctor", 0x2E68C50,
      "48 8D 4C 24 40 E8 ? ? ? ? 90 4C 8D 44 24 40 48 8B D7 48 8D 4C 24 28 E8 ? ? ? ? 48 8B 03 41 B1 01 45 33 C0 "
      "48 8D 54 24 28 48 8B CB FF 90 C0 03 00 00", 0x18);
    F("MCommandPreparer::ctor",   0x2727900, "40 53 48 83 EC 20 48 8D 05 ? ? ? ? 48 89 51 08");
    F("MCommandPreparer::dtor",   0x2727990, "40 53 48 83 EC 20 48 8B D9 48 8D 05 ? ? ? ? 48 89 01 48 8B 49 18 48 85 C9 74 2D");
    F("MCommandPreparer::commit", 0x2729870, "40 53 55 56 57 48 83 EC 28 48 8B EA 48 8B D9 40 32 FF");
    // Embedded Cubase colour picker (AppUI::Colors::Pickers; RTTI guards:
    //   .?AVHSVModel@Pickers@Colors@AppUI@Steinberg@@       0x47039F8
    //   .?AVViewController@Pickers@Colors@AppUI@Steinberg@@ 0x4703DD8)
    F("Pickers::Params::setColor",     0x3606C70, "40 53 55 56 57 48 83 EC 38 48 8B DA 48 8B F9 C7 44 24 20 00 00 00 00 44 0F B7 C2");
    F("Pickers::Params::setSource",    0x3606D40, "48 89 5C 24 10 57 48 83 EC 20 48 8B 1A 48 8B F9 48 8B 49 18");
    F("Pickers::createModel",          0x3603720, "48 89 5C 24 18 48 89 4C 24 08 55 56 57 48 83 EC 30 48 8B F2 48 8B F9 33 ED 89 6C 24 20");
    F("Pickers::ViewController::ctor", 0x3601E40,
      "48 89 5C 24 18 48 89 74 24 20 48 89 4C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 48 8D 05 ? ? ? ? 48 89 01 "
      "C7 41 08 01 00 00 00 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 41 10 "
      "48 8D 05 ? ? ? ? 48 89 41 18 48 8D 41 20 48 89 44 24 38 33 F6");
    F("GTK::Color::fromArgb",          0x38F98F0, "8B C2 C1 E8 10 44 0F B6 C0 8B C2 C1 E8 08");
    F("GTK::Color::rgbToHsv",          0x38FB0F0, "48 89 5C 24 08 48 89 7C 24 10 0F B6 41 01");
    F("Pickers::runPopup",             0x3606AC0, "48 89 5C 24 08 55 56 57 41 56 41 57 48 8D 6C 24 C9 48 81 EC D0 00 00 00 4C 8B F2 45 33 FF");
    // UIWizard::createViewFromNode(wizard, FViewNode*, IController*, binding): sole caller is UIWizard::createViewItem
    // (0x3587C80); hooked by skinext so a declined named-view factory returns NULL before FLayoutNodeGateway (0x3800C50)
    // stamps the tag's size= or parent->addView() inserts it into a flow layout.
    F("UIWizard::createViewFromNode",  0x3588EB0,
      "48 89 5C 24 08 4C 89 44 24 18 48 89 54 24 10 55 56 57 41 54 41 55 41 56 41 57 "
      "48 8D AC 24 40 F4 FF FF 48 81 EC C0 0C 00 00 4D 8B E1 4D 8B F0 4C 8B F9");
    // --- Step 2 colour / popup / live-preview promoted patterns (custom-step2) ---
    F("MEvent::setDirectColor", 0x2749A40,
      "48 89 5C 24 08 57 48 83 EC 20 48 8D 59 28 8B FA 8B 15 ? ? ? ? 48 8B CB E8 ? ? ? ?");
    C("MEvent::getDirectColor", 0x27495B0,
      "48 8D 54 24 30 E8 ? ? ? ? 84 C0 0F 84 ? ? ? ? 8B 54 24 30 48 8D 4C 24 40 E8 ? ? ? ?", 5);
    F("MTrackEvent::getTrackController", 0x2744C80,
      "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 30 8B 15 ? ? ? ? 48 8B F1 48 83 C1 28 E8 ? ? ? ? 48 85 C0 74 ? 0F B7 50 18 F6 C2 02");
    F("MCommand::execute", 0x2724CF0,
      "48 89 5C 24 08 57 48 83 EC 20 48 8B 01 33 D2 48 8B D9 FF 90 E0 00 00 00 48 8B 03 48 8B CB FF 90 C8 00 00 00");
    F("MListNode::markDirty", 0x2733880,
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 8B F2 48 8B D9 09 91 90 00 00 00 F6 C2 08 74 04");
    F("MEventColorControllerBase::updateColorSpec", 0x27877C0,
      "40 53 48 83 EC 40 48 8B D9 48 8D 54 24 50 E8 ? ? ? ? 48 8D 0D ? ? ? ? 48 89 4C 24 20");

    // --- plug-in & mixer-history services (cubays.exp.plugins / cubays.exp.mixer_history) ---
    // FAttribute* FAttributes::find(const FAttributes*, const char* key): looks up "ActionFlags" on PDeviceNode+0x10
    F("FAttributes::find", 0x16164E0,
      "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 70 48 8B FA 48 8B D9 48 83 39 00 75 14 33 C0 4C 8D 5C 24 70");
    // int64_t FAttribute::getInt(const FAttribute*): reads bit 2 of "ActionFlags" (windowized editor open)
    F("FAttribute::getInt", 0x3AA2F00,
      "48 83 EC 28 F6 41 18 01 74 09 48 8B 41 10 48 83 C4 28 C3 E8 ? ? ? ? 48 85 C0 74 27 41 B0 01");

    // --- object layout (16.0.10) ---
    m.offsets = {
        { "MProject.activeRoot",          0xF8 },
        // Edit History for mods (undo.cpp): MRoot -> its GUndoManager, and what the core API reads and calls there
        { "MRoot.impl",                          0x180 },  // 0x178 in 16.0.5 (MRoot grew 8 bytes at +0xC8)
        { "MRootImpl.undoManager",               0xC0 },   // IUndoManager* (= GUndoManager + 0x10)
        { "GUndoManager.iundoManager",           0x10 },
        { "GUndoManager.refcount",               0x08 },   // FObject's
        { "GUndoManager.flags",                  0xB0 },   // bit 0: a batch undo / redo runs
        { "GUndoManager.openAction",             0xB8 },   // GAction* of the open group, null when none
        { "GUndoManager.groupDepth",             0xC0 },
        { "GAction.size",                        0xC0 },   // what beginGroup allocates for one
        { "GAction.targets",                     0x18 },   // TArray<IPtr<IActionTarget>>
        { "GAction.state",                       0x40 },   // 1 done, 2 undone
        { "TArray.vslot.count",                  2 },
        { "TArray.vslot.clear",                  9 },      // releases every element
        { "TArray.vslot.at",                     10 },     // (int) -> the element's address
        { "FObject.vslot.addRef",                1 },
        { "FObject.vslot.release",               2 },      // the deleting dtor (vslot 4) at 0
        { "IUndoManager.vslot.addRef",           1 },
        { "IUndoManager.vslot.release",          2 },
        { "IUndoManager.vslot.addDoneAction",    4 },      // bool (GAction*): absorbed into the open group, or a new step
        { "IUndoManager.vslot.undo",             5 },
        { "IUndoManager.vslot.redo",             6 },
        { "IUndoManager.vslot.grouping",         18 },     // -> GUndoManager + 0x78
        { "IUndoGrouping.vslot.beginGroup",      1 },
        { "IUndoGrouping.vslot.endGroup",        2 },      // bool (const char16_t* title): 1 only when it added a step
        { "MRoot.trackList",              0x90 },
        { "MRoot.projectIface",           0x98 },    // IProject4 subobject inside MRoot
        { "IProject.vslot.getPath",       10 },      // +0x50: IPath* getPath() -> FNPath + 0x10 (borrowed)
        { "FNPath.ipathSubobj",           0x10 },    // IPath subobject inside FNPath
        { "FNPath.name",                  0x18 },    // FString: leaf name (file name or folder leaf)
        { "FNPath.dir",                   0xC8 },    // FString: parent directory path
        { "FNPath.vslot.getName",         26 },      // +0xD0: const FString& (returns +0x18)
        { "FNPath.vslot.getPath",         44 },      // +0x160: const FString& (returns +0xC8)
        { "MRoot.document",               0x188 },   // 0x180 in 16.0.5; PArrangement* this root belongs to (seen live: equals the saved document on Save)
        { "PArrangement.root",            0x108 },   // MRoot* of an open project's document (Back up Project saves a copy without one)
        { "MTrackEvent.track",            0x50 },
        { "MTrackEvent.listNode",         0x58 },    // MListNode (MDataNode); its +0x18 FString is the track name
        { "MTrackEvent.colorController",  0xA8 },    // MTrackEventColorController (null on folders, some FX / Group / VCA tracks)
        { "MTrackEvent.vslot.isSelected", 40 },      // +0x140: bool isSelected(), the filter of Tracks::collectSelected
        { "MDataNode.name",               0x18 },
        { "PDeviceNode.deviceName",       0x60 },    // Binding::StringValue "deviceName" (Group / FX / VCA name)
        { "StringValue.string",           0x40 },    // FString inside Binding::StringValue
        { "Track.vslot.getDeviceNode",    28 },
        { "MTrack.deviceNode",            0xC8 },    // what slot 28 returns: all six MTrack-family vtables (MTrack, MAudioTrack, MAutomationTrack, MInstrumentTrack, MMidiTrack, Video::MVideoTrack) use 0x1c80010 = mov rax,[rcx+0xC8]; ret
        { "FObject.vslot.isTypeOf",       7 },
        { "FNode.vslot.getName",          26 },
        { "FNode.vslot.countChildren",    31 },
        { "FNode.vslot.getChild",         32 },
        { "VSTChannel.inserts",           0x1620 },
        { "VSTChannel.modulators",        0x1618 },    // ASlotFolder "Modulators": fixed slot count made with the channel (0x2C2B990), APluginSlot each (selector category 10)
        { "ModService.vslot.removeModulator", 52 },    // +0x1A0: bool (APluginSlot*, bool checkOnly): Cubase's Remove (removeModulatorLater's lambda)
        { "ModService.vslot.moveModulator",   55 },    // +0x1B8: bool (APluginSlot* src, APluginSlot* dst, bool duplicate, bool checkOnly): the card menu's "move to"
        { "ModService.vslot.sourcesOfDevice", 30 },    // +0xF0: vector<DeviceParamID>* (vector* out, int64 deviceId): a modulator's outputs
        { "ModService.vslot.startLearn",  47 },        // +0x178: void (const DeviceParamID* source, int64 restrictDevice, const Connection* tmpl)
        { "ModService.vslot.stopLearn",   48 },        // +0x180: void (const DeviceParamID* source, const Connection* tmpl): only when both match the running learn
        { "ModService.learnOn",           0x1B8 },     // int32: 1 while a learn runs (the touch hook 0x1C114A0 reads it)
        { "ModService.learnSource",       0x1C0 },     // DeviceParamID of the running learn
        { "ModService.learnTemplate",     0x1E0 },     // Connection template of the running learn: source / target ids (32 B) compared by stopLearn
        { "ModService.vslot.addListener", 1 },         // void (IListener*): under the service mutex (+0xA8)
        { "ModService.vslot.removeListener", 2 },      // void (IListener*)
        { "ModService.vslot.tryCreateConnection", 7 }, // int (const ConnectionAddress*, bool checkOnly): 6 made / would be
        { "ModService.vslot.removeConnection", 8 },    // void (const ConnectionAddress*)
        { "ModService.vslot.updateConnection", 9 },    // void (Connection* copy): config 16 B; releases the copy's +0x38
        { "ModService.vslot.activateConnection", 11 }, // void (const ConnectionAddress*, bool on)
        { "ModService.vslot.connectionsForSource", 31 },       // vector<Connection>* (vector* out, const DeviceParamID*)
        { "ModService.vslot.connectionsForTargetDevice", 32 }, // vector<Connection>* (vector* out, int64 deviceId)
        { "ModService.vslot.getRootValue", 44 },       // bool (IEditController*, const DeviceParamID*, double* out)
        { "Effect.instance",              0x50 },      // VstCtrlInternalEffect: IInstance subobject; vslot 3 = int64 runtime device id
        { "Instance.vslot.id",            3 },
        { "ModulatorsUIContext.size",     0x70 },
        { "ModulatorsUIContext.keepTrack", 0x18 },
        { "ModulatorsUIContext.track",    0x20 },
        { "ModulatorsCtrl.size",          0x1B8 },     // breakout / Lower Zone controller (openBreakout's operator new)
        { "ModulatorsCtrl.context",       0xC8 },      // ModulatorsUIContext* (read by the Lower Zone open-in-window: isLowerzoneOpenInWindow)
        { "ModulatorsCtrl.windowRef",     0x1B0 },     // WeakAddressRef* of the breakout window (closeWindow's signature)
        { "ModulatorsCtrl.icontroller",   0x10 },      // IController subobject: UIWizard::createView's controller
        { "ModulatorsCtrl.vtSlots",       28 },        // primary vtable slots of both controllers
        { "ModulatorsCtrl.vslot.openInOtherPlace", 25 },
        { "ModulatorsCtrl.vslot.isInLowerzone",    26 },   // checkCondition("isInLowerzone") (0x1BFCC00)
        { "ModulatorsCtrl.vslot.onCommand",        27 },   // key command handler: Open Modulators in Window / in Lower Zone
        { "UWindow.weakSubobj",           0x20 },      // what WeakAddressRef::get takes (closeWindow's signature: lea rcx,[rdx-0x20])
        { "PlugFrame.hwnd",               0x30 },      // HWND in what Win32PlugFrame::create returns (Win32PlugView + 0x40)
        { "APluginSlot.index",            0x280 },
        { "APluginSlot.vslot.getDevice",  117 },
        { "APluginSlot.vslot.setDeactivated", 126 },   // setDeactivated(bool, bool, bool): flag 0x40
        { "APluginSlot.vslot.isDeactivated",  127 },
        { "APluginSlot.value.on",         0x348 },   // Binding::Value "on" (tag 0x1002); 1 = active
        { "APluginSlot.vslot.setBypass",  131 },
        { "APluginSlot.vslot.isBypassed", 132 },
        { "APluginSlot.value.bypass",     0x398 },   // Binding::Value "bypass" (tag 0x1006); IValue at +0x10
        { "APluginSlot.value.effectType", 0x5A8 },   // VstEffectTypeValue (tag 0x101D): 0 = no effect, N = registry id + 1
        { "AppScene.scene",               0x10 },
        { "Scene.vslot.getSceneColor",    5 },       // ARGB, 0 = not ready
        { "Scene.vslot.getAlgorithm",     7 },
        { "Algorithm.vslot.getColor",     6 },       // uint32 getColor(uint16 role), 0xAARRGGBB
        { "Algorithm.vslot.getMode",      2 },       // int: 2 dark, 3 light
        { "Algorithm.vslot.getContrast",  5 },       // float* getContrast(float* out), default 0.5
        { "Algorithm.vslot.getFg",        10 },      // ARGB that positive offsets move towards
        { "Algorithm.vslot.getBg",        11 },      // ARGB that negative offsets move towards
        { "Algorithm.roleCount",          0xE4 },    // roles 0..0xE3 in the offset table
        { "UDesktop.mouseIface",          0x60 },    // secondary interface; vslot 3 = getMousePosition(Point*)
        { "UDesktop.vslot.mousePosition", 3 },
        { "PDeviceNode.vslot.getValueByTag", 59 },
        { "Effect.tag.edit",              0x1005 },  // "edit" value: setInt(1) opens the plugin window
        { "IValue.vslot.getInt",          5 },
        { "IValue.vslot.setInt",          6 },
        { "FString.buffer",               0x08 },
        { "FString.flags",                0x10 },    // bits 0..29 length, bit 30 = wide
        // The font object DrawDevice::measureText / destroyFont take (their `this`): float size, uint16 style bits (the native text
        // format's weight, style and underline), the name FString, and the native text format Cubase caches there by name, size and
        // style (null until it is first needed, and again after any of the other three changes).
        { "DrawFont.size",                0x00 },
        { "DrawFont.flags",               0x04 },
        { "DrawFont.name",                0x18 },
        { "DrawFont.format",              0x30 },
        { "Effect.editControllerHost",    0x5B0 },
        { "VstEditController.controller", 0x28 },
        { "Effect.componentHandler",      0x480 },
        { "Effect.openEditor",            0x4C8 },
        { "UValueContainer.size",         0xC0 },
        { "UValueContainer.primarySlots", 25 },
        { "UValueContainer.icontrollerSlots", 12 },
        { "FController.vslot.onValueChanged", 17 },
        { "IController.vslot.checkCondition", 5 },
        { "BindingValue.tag",             0x24 },
        { "StringValue.size",             0x58 },
        { "IntValue.size",                0x50 },    // Binding::IntValue (Cubase news 0x50 at 0x21A5024)
        { "UScrollValue.size",            0x70 },    // Cubase news 0x70 for it when a controller is asked for its scroll value
        { "StringValue.text",             0x40 },    // FString
        { "IntDefValue.size",             0x58 },
        { "UIWizard.vslot.createView",    25 },
        { "UView.flags",                  0x28 },    // bits 8..11 = size flags (0xF00: resizable)
        { "UView.flag.attached",          0x200000 },// set by UView::attached, cleared by removed
        { "UView.parent",                 0x20 },
        { "UView.vslot.getWindow",        94 },
        { "UView.node",                   0x30 },    // UI::View node: the platform-independent view
        { "UView.vslot.insertView",       70 },
        { "UView.vslot.removeView",       71 },
        { "FObject.refCount",             0x08 },    // addRef = vslot 1, release = vslot 2
        { "UINode.frame",                 0x200 },   // Rect (int32 l, t, r, b), parent coordinates
        { "UINode.owner",                 0x138 },   // owning UView (null for nodes without one)
        { "UINode.children",              0x198 },   // SafeArray<UI::View*>: data, byte size at +8
        { "UWindow.platformHolder",       0x50 },    // -> +0x80 Platform::Window (null until the window is realized)
        { "UWindow.platformWindow",       0x80 },
        { "UPlugView.impl",               0x58 },
        { "UPlugView.Impl.plugView",      0x20 },    // the hosted IPlugView
        { "UPlugView.Impl.platformView",  0x78 },    // Win32PlugView, null when the attach failed
        { "PlugZoneComponentIPlugView.size",     0x48 },
        { "PlugZoneComponentIPlugView.context",  0x38 },
        { "PlugZoneComponentIPlugView.plugView", 0x40 },   // IPlugView*, released by the wrapper
        { "FObject.vslot.addDependent",          8 },
        { "FObject.vslot.removeDependent",       9 },
        { "UContainer.vslot.relayout",           82 },
        { "Effect.controllerSubobj",             0x40 },   // IController passed to findWindowByController
        { "UINode.id",                           0x10 },   // std::string id inside UI::View node
        { "UINode.sizeConstraints",              0xD0 },   // 6 doubles: sizeW/H, minW/H, maxW/H
        { "Win32PlugView.frameSubobj",           0x10 },   // IPlugFrame* passed to Canvas::setFrame
        { "Win32PlugView.uplugFrame",            0x28 },   // UPlugView + 0x38
        { "Win32PlugView.plugView",              0x30 },   // IPlugView* (top Canvas)
        { "UPlugView.frameSubobj",               0x38 },
        { "LowerZoneHeightPersistency.lowerZone",0x30 },   // TabZoneView*
        { "InnerResizeHandler.container",        0x30 },   // UContainer* being dragged
        { "InnerResizeHandler.dragging",         0x58 },   // uint8_t: non-zero while divider drag is active
        // --- plug-in window top-bar layout (16.0.10) ---
        { "FObject.vslot.changed",               10 },     // +0x50: void changed(int32 msg)
        { "FObject.vslot.deferUpdate",           11 },     // +0x58: void deferUpdate(int32 msg): queued only for an object with dependents
        { "UpdateManager.vslot.cancelUpdates",   3 },      // IUpdateManager vtable 0x483BFC0 slot 3 (== IUpdateManager::cancelUpdates)
        { "UpdateManager.vslot.triggerDeferredUpdates", 4 }, // IUpdateManager vtable 0x483BFC0 slot 4 (== IUpdateManager::triggerDeferredUpdates)
        { "UpdateHandler.managerSubobj",         8 },      // IUpdateManager* = gUpdateHandler + 8 (the handler's +0x18)
        { "UpdateHandler.lockCs",                0x18 },   // the FLock's CRITICAL_SECTION = gUpdateHandler + 0x18 (handler +0x28)
        { "UpdateManager.queue",                 0x38 },   // -> block holding the deferred-update deque
        { "UpdateQueue.deferredCount",           0x4020 }, // size of that deque; entries are {canonical FObject*, int32 msg}
        { "CmObject.vslot.notify",               22 },     // +0xB0: tresult notify(FMessage*)
        { "IController.vslot.lookupValue",       4 },      // +0x20: Binding::Value* lookupValue(const char*)
        { "IController.vslot.getObject",         6 },      // +0x30: FObject* getObject(const char*)
        // --- track Inspector sections (inspector.cpp) ---
        { "IController.vslot.getSubController",  6 },      // +0x30: IController* (borrowed) by name, e.g. "trackController"
        { "CustomSettings.ModelCache.models",    0x08 },   // std::map<std::string, ModelImpl*>
        { "CustomSettings.Model.vslot.getRoot",  2 },      // ItemImpl** getRoot(ItemImpl** out), add-ref'd (model + 0x88)
        { "CustomSettings.Model.vslot.focusPath", 4 },     // const std::vector<std::string>* (model + 0xA0)
        { "CustomSettings.Item.vslot.condition", 13 },     // const std::string* (item + 0xC8)
        { "CustomSettings.Item.vslot.setCondition", 14 },  // void setCondition(const std::string&) (0x3738ED0)
        { "CustomSettings.Item.vslot.focusId",   17 },     // const std::string* (what ItemFocusIDFilter compares)
        { "CustomSettings.Item.vslot.findChild", 62 },     // ItemImpl* (borrowed) first direct child the filter accepts
        { "CustomSettings.Item.vslot.removeChild", 68 },   // void removeChild(ItemImpl*) (0x3738DB0): no notification
        { "TrackInspectorController.iController", 0x10 },  // its IController sub-object (kInspectorSlotUses)
        { "ProviderRegistry.root",               0x20 },   // root PathEntry, embedded (ProviderRegistry::instance + 0x20)
        { "PathEntry.name",                      0x08 },   // std::string path segment (0x36FDC40 compares it)
        { "PathEntry.flags",                     0xD8 },   // int32 ZoneComponentDesc.flags; 1 = no tab (0x3844B40)
        { "PathEntry.creator",                   0xE0 },   // ICreator*, null for a bare path node
        { "PathEntry.children",                  0x110 },  // std::vector<PathEntry*>
        { "PlugZoneComponentCreator.iCreator",     0x18 }, // the ICreator sub-object PathEntry.creator points at (0x58 bytes in all)
        { "PlugZoneComponentCreator.viewListener", 0x28 }, // its IViewListener sub-object (vtable 0x47292F0): on every view it creates
        { "PlugZoneComponentCreator.observers",    0x38 }, // std::vector<PlugZoneObserverInfo*> (begin / end / cap at +0x38 / +0x40 / +0x48): one entry per view
        { "PlugZoneObserverInfo.view",             0x30 }, // the view the listener is on (the zone wrapper for an IPlugView); raw, no reference
        { "PlugZoneObserverInfo.out",              0x38 }, // what the provider's createView returned (the IPlugView of a wrapped one); raw
        { "IValue.vslot.toString",               3 },      // +0x18: void toString(char16_t buf[128])
        { "BindingValue.vslot.getMin",           29 },     // +0xE8: int32 getMin()
        { "BindingValue.vslot.getMax",           31 },     // +0xF8: int32 getMax()
        { "BindingValue.vslot.valueAtIndex",     64 },     // +0x200: void valueToString(int32 idx, FString&)
        { "PDeviceNode.deviceSubobj",            0x48 },   // IDevice subobject on PDeviceNode / VstCtrlEffect
        { "IDevice.vslot.getPath",               12 },     // +0x60: const char* getPath()
        { "PDeviceNode.vslot.getProgramList",    84 },     // +0x2A0: PProgramList* (int32 unit)
        { "PDeviceNode.vslot.getPresetChoiceValue", 89 },  // +0x2C8: PPresetChoiceValue*
        { "PDeviceNode.vslot.getUnitCount",      90 },     // +0x2D0: int32 unit count
        { "PDeviceNode.vslot.getUnitNode",       91 },     // +0x2D8: VstUnitNode* (index)
        { "ProgramList.vslot.getProgramCount",   45 },     // +0x168: int32 program count
        { "ProgramList.vslot.getSubListCount",   66 },     // +0x210: int32 sublist count
        { "Effect.modConnHandler",               0x420 },  // ModulationConnectionHandler* (lazy)
        { "ModConnHandler.hasConnections",       0x60 },   // uint8_t: 1 iff >= 1 active modulation connection
        { "UMenu.size",                          0xE8 },
        { "UMenu.flags",                         0x50 },
        { "UMenu.itemsSubobj",                   0xD0 },
        { "UMenu.vslot.removeAll",               6 },      // +0x30 on menu + 0xD0: removes all items/submenus
        { "UMenu.vslot.countItems",              8 },      // +0x40 on menu + 0xD0
        { "FMessage.size",                       0x40 },
        { "FMessage.attrSubobj",                 0x18 },
        { "FString.size",                        0x18 },
        { "UPopupWindow.size",                   0x70 },
        { "UHostPlugView.window",                0x38 },   // IPlugView* + 0x38: the UChildWindow attached() made (+0x40: the hosted UView)
        { "UWindow.flags",                       0x40 },
        { "UWindow.vslot.show",                  36 },     // +0x120
        { "UWindow.vslot.addView",               69 },     // +0x228
        { "PPresetChoiceController.size",        0x108 },
        { "PPresetChoiceController.provider",    0xC8 },
        { "PPresetChoiceController.popupWindow", 0xE0 },
        { "FocusedQC.dirty",                     0x230 },  // uint8_t: project-dirty flag (0x29985E0)
        { "FocusedQC.value.locked",              0x2D0 },  // Binding::Value "locked" (tag 1)
        { "FocusedQC.value.focusedDevicePath",   0x310 },  // Binding::StringValue "focusedDevicePath" (tag 2)
        { "FocusedQC.value.isFollowingPlugin",   0x458 },  // Binding::Value "isFollowingPluginWindowFocus" (tag 6)
        { "FocusedQC.lockSourceMode",            0x4A8 },  // int32: 0 track, 1 pluginWindow, 2 preserve
        // --- plug-in Quick Controls ---
        { "Effect.qcNode",                       0x520 },  // PPlugQuickControls* on a VstCtrlInternalEffect (non-null after load; null: vslot below makes it)
        { "Effect.vslot.createQuickControls",    179 },    // +0x598 (178 in 16.0.5: 16.0.10 inserted slot 160): creates the node and stores it at Effect.qcNode
        { "QcNode.icontroller",                  0x40 },   // IController sub-object of the node (lookupValue: QDestination<n>, QuickControl<n>, QDestVaStyle<n>; 1-based)
        { "QcNode.iquick",                       0x250 },  // IQuickControls sub-object (vtable 0x4379100)
        { "IQuickControls.vslot.count",          3 },      // +0x18: int count() = 8
        { "IQuickControls.vslot.getDestination", 4 },      // +0x20: IUnknown* (the parameter value's IValue, Binding::Value + 0x10), null for an empty slot
        { "IQuickControls.vslot.setDestination", 5 },      // +0x28: HRESULT (int slot, IUnknown* value + 0x10); null clears; 0x80070057 for a non-plug-in value
        { "QcNode.vslot.removeAll",              68 },     // +0x220: clears every slot, no confirmation (the skin button's value asks)
        { "VstParam.tagBase",                    0x1069 }, // Binding::Value tag of a VST3 parameter = ParamID + this (getValueByTag)
        // --- track Quick Controls: the track's node (PQuickControls, same layout as the plug-in's) under its channel ---
        { "Channel.icontroller",                 0x40 },   // VSTChannel's IController: getObject("quickControls") -> node + QcNode.icontroller (0x29A1970)
        { "QcNode.learnSlot",                    0x4E0 },  // int32: the slot Cubase's learn assigns (PQuickControls::selectSlot sets it)
        { "BindingValue.owner",                  0x28 },   // the value's owner (a PDeviceNode for a parameter; 0x29963B0)
        { "IValue.vslot.edit",                   15 },     // +0x78: void edit(bool): true beginEdit (primary vslot 45), false endEdit (46); a QCValueProxy forwards both
        // key commands (keycmd.cpp): GCommandManager, its ICommandManager sub-object (vtable 0x4714640, 11 slots)
        { "CommandManager.icm",                  0x20 },   // ICommandManager*
        { "CommandManager.bindings",             0xF8 },   // CmOrderedArray of GKeyCommand (live bindings)
        { "CommandManager.orphans",              0x120 },  // CmLinkedList of GKeyCommand: file bindings of unknown commands
        { "ICommandManager.vslot.register",      0 },      // (cat, name, const wchar_t* desc, const u32* key, group) -> GCommand*
        { "ICommandManager.vslot.addKey",        2 },      // (cat, name, const u32* key) -> bool; refuses a used key
        { "ICommandManager.vslot.find",          3 },      // (cat, name) -> GCommand* or null
        { "ICommandManager.vslot.findBinding",   4 },      // (const u32* key) -> GKeyCommand* by normalised hash (+0x14)
        { "ICommandManager.vslot.execute",       5 },      // (GCommand*, int 0) -> u64: what a bound key press runs (0x367ec30)
        { "ICommandManager.vslot.addHandler",    8 },      // (handler*): vslot 0 = u64 (self, cat, name, char canOnly)
        { "ICommandManager.vslot.removeHandler", 9 },
        { "CmContainer.vslot.count",             26 },     // +0xD0, CmLinkedList and CmOrderedArray
        { "CmOrderedArray.vslot.at",             33 },     // +0x108 (int index)
        { "CmLinkedList.vslot.remove",           30 },     // +0xF0 (item) -> bool: unlinks; an owning list (mode 1-2) releases it
        { "CmLinkedList.vslot.newIterator",      39 },     // +0x138 -> heap iterator, vslot 0 = deleting dtor
        { "CmIterator.vslot.next",               2 },      // -> item or null
        { "GCommand.display",                    0x40 },   // FString: the command's text in Cubase's UI language
        { "GKeyCommand.key",                     0x10 },   // u32: u16 key, flags byte, modifier byte
        { "GKeyCommand.category",                0x18 },   // FString
        { "GKeyCommand.name",                    0x30 },   // FString
        { "FDefaultPool.applied",                0x99 },   // u8: 1 once applyAll ran ("Global Settings")
        // --- Colour popups, Settings colour page & embedded picker (Custom T1/T2) ---
        { "Preferences.Manager.root",                  0x20 },   // root Preferences::Node inside Preferences::Manager (openEditor 0x3596490)
        { "ColorSetPreferenceController.leafSubobj",   0x28 },   // leaf.b in preference tree = ctrl + 0x28 (0x2E5E800)
        { "ColorPopup.selectionAccessor",              0x200 },  // ApplyColorFromColorSetPopupController -> SelectionAccessor*
        { "SelectionAccessor.focusedView",             0x30 },   // GuardPtr<MTimeView>
        { "ColorPopup.ifaceSubobj",                    0x28 },   // shared colour-set popup interface (vslot 3 IColorSet*, vslot 4 colorIndex)
        { "ColorPopup.vslot.getColorSet",              3 },
        { "ColorPopup.vslot.getIndexValue",            4 },
        { "EventColorCtrl.colorIndex",                 0x120 },  // MTrackEventColorController / MEventColorController colorIndex IntValue*
        { "SelectColorCtrl.colorIndex",                0x150 },  // SelectColorFromColorSetPopupController colorIndex IntDefValue*
        { "BindingValue.vslot.setMax",                 32 },     // +0x100: raise max on entries 2/3 after append
        { "UWindow.vslot.close",                       120 },    // +0x3C0: UPopupWindow / UPanel close
        { "Pickers.ViewController.model",              0x30 },
        { "Pickers.ViewController.window",             0x40 },
        { "Pickers.Model.valueContainer",              0x60 },
        { "Pickers.Model.vslot.getColor",              3 },
        { "Pickers.Model.vslot.init",                  10 },
        { "Pickers.Model.vslot.recompute",             11 },
        { "Pickers.Model.vslot.cancel",                15 },
        { "Pickers.Model.vslot.accept",                16 },
        // --- plug-in & mixer-history services (cubays.exp.plugins / cubays.exp.mixer_history) ---
        { "FNode.vslot.getParent",                     30 },     // +0xF0: FNode* getParent()
        { "BindingValue.vslot.isAutomatable",          47 },     // +0x178: bool isAutomatable()
        { "BindingValue.vslot.isEditing",              59 },     // +0x1D8: bool isEditing()
        { "IValue.vslot.getNormalized",                28 },     // +0xE0: float getNormalized()
        { "Effect.vslot.resync",                       178 },    // +0x590 (177 in 16.0.5): void resync(1, 1, 0)
        { "InstanceRepo.vslot.getInstance",            14 },     // +0x70: IInstance* getInstance(uint64)
        { "LegoContext.vslot.getStudio",               6 },      // +0x30: PStudio* getStudio()
        { "LegoContext.vslot.getTransport",            7 },      // +0x38: ITGTransport* getTransport()
        { "PStudio.vslot.findDevice",                  43 },     // +0x158: PDeviceNode* findDevice(const char*)
        { "TGTransport.vslot.getTimeSec",              48 },     // +0x180: double getTimeSec()
        { "VstHistoryService.vslot.addState",          3 },      // +0x18: int32 addState(&holder)
        { "VstHistoryService.vslot.getState",          4 },      // +0x20: void getState(&out, int64 idx)
        { "VstHistoryState.vslot.asValueState",        5 },      // +0x28: ValueState* asValueState()
        { "VstHistoryValueState.vslot.getInstanceId",  4 },      // +0x20: const uint64_t* getInstanceId()
        { "VstHistoryHost.vslot.makeValueState",       9 },      // +0x48: makeValueState(&out, &timeSec, &id, &tag, double)
        { "GDeviceChange.vslot.redo",                  27 },     // +0xD8: GDeviceChange::redo wrapper
        { "BindingValue.ivalue",                       0x10 },   // Binding::Value -> IValue subobject
        { "PDeviceNode.attrs",                         0x10 },   // PDeviceNode -> FAttributes ("ActionFlags")
        { "Effect.slotKind",                           0x458 },  // VstCtrlInternalEffect -> slot kind (2=insert, 8=synth)
        { "Effect.compHost",                           0x5A8 },  // VstCtrlInternalEffect -> component host (+0x28 = IComponent*)
        { "Effect.presetName",                         0x9D8 },  // VstCtrlInternalEffect -> Binding::StringValue* presetName (0x9B0 in 16.0.5)
        { "VSTMixerDevice.synthFolder",                0x960 },  // VSTMixerDevice -> ASlotFolder* ("VST Instruments")
        { "ASynthSlot.audioUnit",                      0x698 },  // ASynthSlot -> audio output holder
        { "AudioUnit.outputsBegin",                    0x190 },  // std::vector<Output*>::begin
        { "AudioUnit.outputsEnd",                      0x198 },  // std::vector<Output*>::end
        { "VstHistoryHost.iface",                      0x10 },   // VstHistoryHost -> IVstHistoryHost subobject
        { "VstHistoryHost.stateMgr",                   0x18 },   // VstHistoryHost -> VstHistoryServiceDefault* (+0x10 iface)
        { "VstHistoryService.vecBegin",                0x08 },   // std::vector<IState*>::begin (relative to +0x10 iface)
        { "VstHistoryService.vecEnd",                  0x10 },   // std::vector<IState*>::end (relative to +0x10 iface)
        { "Tracker.quietSec",                          0x58 },   // TrackedCallListener::quietPeriodSec (double)
        { "ProjectData.pendingHead",                   0x00 },   // ProjectData::pending._Myhead
        { "ProjectData.pendingSize",                   0x08 },   // ProjectData::pending._Mysize
        { "ProjectData.lastChangeSec",                 0x20 },   // ProjectData::lastChangeTimeSec (double)
        { "ProjectData.pendingStruct",                 0x28 },   // ProjectData::pendingStructuralAction (GDeviceAction*)
        { "ProjectData.lastCommitSec",                 0x38 },   // ProjectData::lastCommitTimeSec (double)
        { "ProjectData.beforeHead",                    0x50 },   // ProjectData::stagedBefore._Myhead
        { "ProjectData.afterHead",                     0x60 },   // ProjectData::stagedAfter._Myhead
        { "ProjectData.stagedHead",                    0x70 },   // ProjectData::stagedKeys._Myhead
        { "ProjectData.stagedSize",                    0x78 },   // ProjectData::stagedKeys._Mysize
        { "RbNode.isNil",                              0x19 },   // MSVC std::_Tree_node::_Isnil
        { "RbNode.key",                                0x20 },   // MSVC std::_Tree_node::_Myval (ValueKey)
        { "GDeviceChange.type",                        0x20 },   // GDeviceChange::type (1 = value change)
        { "GDeviceChange.instanceId",                  0x30 },   // GDeviceChange::instanceId (uint64_t)
        { "GDeviceChange.tag",                         0x38 },   // GDeviceChange::tag (uint32_t)
        { "GDeviceChange.text",                        0x40 },   // GDeviceChange::text (FString)
        { "GDeviceChange.action",                      0x60 },   // GDeviceChange::action (GDeviceAction*)
        { "GDeviceChange.channel",                     0xD8 },   // GDeviceChange::InstanceWeakPtr<PMixerChannel>
        { "GDeviceChange.undoStateIdx",                0x148 },  // GDeviceChange::undoValueStateIndex (int32_t)
        { "GDeviceChange.redoStateIdx",                0x14C },  // GDeviceChange::redoValueStateIndex (int32_t)
        { "GAction.title",                             0x78 },   // GAction::title (FString)
        // History carrier (pushValueCarrier): the GDeviceAction / GDeviceChange that commitKey builds (0x2CF330B .. 0x2CF3553)
        { "GDeviceAction.size",                        0x120 },  // bytes allocated for a GDeviceAction (mov ecx at 0x2CF3312)
        { "GDeviceChange.size",                        0x150 },  // bytes allocated for a GDeviceChange (mov ecx at 0x2CF3461)
        { "GDeviceChange.actionTarget",                0x10 },   // IGActionTarget subobject (second vtable); GAction::append takes change + this
        { "GDeviceChange.beforeValue",                 0x24 },   // float: the value before the change (Undo)
        { "GDeviceChange.afterValue",                  0x28 },   // float: the value after the change (Redo)
        { "GDeviceChange.listener",                    0x58 },   // MixerChannelListener* (null until initFromInstanceId)
        { "GDeviceChange.weakDevice",                  0x68 },   // InstanceWeakPtr<PDeviceNode> (ctor 0x1BE1C80)
        { "GDeviceChange.weakSlot",                    0x88 },   // InstanceWeakPtr<ASlot> (ctor 0x2CEA460)
        { "GDeviceChange.weakSlotFolder",              0xA8 },   // InstanceWeakPtr<ASlotFolder> (ctor 0x2CEA5C0)
        { "GDeviceChange.weakChannel",                 0xC8 },   // InstanceWeakPtr<PMixerChannel> (ctor 0x2CEA880); its pointer is GDeviceChange.channel
        { "GDeviceChange.weakTarget",                  0xE8 },   // InstanceWeakPtr<PDeviceNode>: a device-state change's target (ctor 0x1BE1C80)
        { "GDeviceChange.weakMidiChannel",             0x108 },  // InstanceWeakPtr<PMidiChannel> (ctor 0x2CEA720)
        { "GDeviceChange.weakMidiChannel2",            0x128 },  // InstanceWeakPtr<PMidiChannel>, the second one (ctor 0x2CEA720)
        // cubays.exp.plugins: values, not offsets
        { "Effect.slotKind.insert",                    2 },      // Effect.slotKind of an insert slot, shared by strips and modulators (APluginSlot kind at slot+0x284; save of "SlotType" tests it, 0x16358B5)
        { "Effect.msg.presetLoaded",                   0x40E },  // message loadPreset sends through FObject::changed (FObject.vslot.changed) after a preset load (0x206C727)
        // --- Step 2 colour, popup, picker & skin service offsets/vslots (custom-step2) ---
        { "IValue.vslot.setActive",                    13 },
        { "IValue.vslot.isActive",                     14 },
        { "BindingValue.vslot.setIntSilent",           27 },
        { "BindingValue.vslot.getInt",                 28 },
        { "IColorSet.vslot.getColor",                  4 },
        { "MRoot.vslot.traverse",                      120 },
        { "IProject.vslot.isModified",                 21 },
        { "IUndoManager.vslot.getTopAction",           7 },
        { "MEventColorCtrl.vslot.notifyColorChanged",  29 },
        { "EventColorCtrl.vslot.update",               17 },
        { "EventColorCtrl.vslot.getHistoryName",       27 },
        { "MEvent.vslot.getSublist",                   70 },
        { "MEvent.vslot.getParent",                    75 },
        { "MEvent.vslot.isLocked",                     90 },
        { "MListNode.vslot.notifyChanged",             31 },
        { "MTimeView.vslot.getSelection",              121 },
        { "MSelection.vslot.isEmpty",                  27 },
        { "MSelection.vslot.newIterator",              39 },
        { "MSelectionIterator.vslot.dtor",             0 },
        { "MSelectionIterator.vslot.done",             1 },
        { "MSelectionIterator.vslot.next",             2 },
        { "MCommand.vslot.doIt",                       25 },
        { "MCommand.vslot.undo",                       26 },
        { "IWin32Window.vslot.hwnd",                   3 },
        { "Pickers.Model.vslot.getValue",              1 },
        { "Pickers.ViewController.vslot.update",       17 },
        { "IndexColorCell.vslot.apply",                126 },
        { "IndexColorCell.vslot.onMouseDown",          44 },
        { "MProjectList.vslot.contains",               36 },
        { "UColorSet.colors",                          0x18 },
        { "UColorSet.icolorSet",                       0x10 },
        { "UColor.size",                               0x18 },
        { "UColor.gtk",                                0x10 },
        { "IntValue.value",                            0x40 },
        { "IntValue.max",                              0x48 },
        { "EventColorCtrl.target",                     0x108 },
        { "EventColorCtrl.root",                       0x110 },
        { "EventColorCtrl.useDefault",                 0x130 },
        { "EventColorCtrl.defaultColor",               0x138 },
        { "ApplyColorCtrl.root",                       0x118 },
        { "ApplyColorCtrl.valueContainer",             0x128 },
        { "SelectColorCtrl.useDefault",                0x160 },
        { "MColorCommand.flags",                       0x20 },
        { "MColorCommand.target",                      0x28 },
        { "MColorCommand.parent",                      0x30 },
        { "MColorCommand.directArgb",                  0x3C },
        { "MMacroCommand.listHead",                    0x48 },
        { "CmDLinkedList.nodeNext",                    0x00 },
        { "CmDLinkedList.nodeElem",                    0x08 },
        { "MCommandPreparer.size",                     0x40 },
        { "MEventColoringTransformerTraversal.size",   0x20 },
        { "UINode.flags",                              0x08 },
        { "UINode.bounds",                             0x1F0 },
        { "UControl.value",                            0x48 },
        { "IndexColorCell.slot",                       0x58 },
        { "Pickers.ViewController.size",               0x58 },
        { "Pickers.ViewController.icontroller",        0x10 },
        { "Pickers.Model.fobject",                     0x08 },
        { "Pickers.Model.changedSubobj",               0x10 },
        { "Pickers.Params.size",                       0x40 },
        { "Pickers.Params.source",                     0x18 },
        { "Pickers.Params.templateOverride",           0x20 },
        { "PTrackController.colorController",          0x40 },
        { "MProject.projectList",                      0x78 },
        // Sub-object offsets the colour / skin services used as raw numbers (review of custom-step2): each is the
        // adjustment of the secondary vtable's thunk, probed by verify_offsets.py.
        { "ColorPopup.icontrollerSubobj",              0x10 },   // popup controller -> its IController sub-object: the site pointer of a skin view; controller = site - this
        { "EventColorCtrl.icontrollerSubobj",          0x10 },   // MTrackEventColorController -> its IController sub-object, which MTrackEvent / PTrackController hold; controller = it - this
        { "BindingValue.ivalueSubobj",                 0x10 },   // Binding::Value -> its IValue sub-object (setInt / setActive / isActive)
    };
    return m;
}

Map g_map;
std::map<std::string, uintptr_t> g_resolved;
bool g_trusted = false;
std::string g_trustNote = "symbol map not loaded";

Kind kindFrom(const std::string& s)
{
    if (s == "call") return Kind::Call;
    if (s == "global") return Kind::Global;
    return Kind::Func;
}

void mergeJson(const std::wstring& path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return;
    std::ostringstream ss; ss << f.rdbuf();
    json::Value v; std::string err;
    if (!json::parse(ss.str(), v, err)) { CU_LOGE("map %s: %s", narrow(path).c_str(), err.c_str()); return; }
    Map over;
    over.build = v["build"].str();
    for (auto& [name, d] : v["symbols"].o) {
        Def def;
        def.rva = (uint32_t)strtoul(d["rva"].str("0").c_str(), nullptr, 0);
        def.sig = d["sig"].str();
        def.adjust = (int)d["adjust"].num(0);
        def.kind = kindFrom(d["kind"].str("func"));
        def.dispAt = (int)d["dispAt"].num(3);
        def.len = (int)d["len"].num(7);
        over.symbols[name] = def;
    }
    for (auto& [name, d] : v["offsets"].o) over.offsets[name] = (int32_t)d.num(0);
    // A map for another build keeps nothing the built-in map read from its own build (symbols_logic.h): no stale RVA
    // counts as a moved symbol (which would untrust the whole map), no stale offset is read as trusted.
    std::string prevBuild = g_map.build;
    logic::MergeResult r = logic::mergeOverride(g_map, over);
    if (r.otherBuild)
        CU_LOGW("map override %s is for build %s, not %s: %zu symbol(s) it does not list resolve by signature only, "
                "%zu offset(s) it does not list are unset", narrow(path).c_str(), over.build.c_str(), prevBuild.c_str(),
                r.droppedRvas, r.droppedOffsets);
    CU_LOGI("map override %s loaded", narrow(path).c_str());
}

uintptr_t resolveOne(const std::string& name, const Def& d, bool exactBuild)
{
    const auto& img = hooks::host();
    uintptr_t at = 0;
    if (!d.sig.empty()) {
        auto hits = hooks::scan(d.sig.c_str());
        if (hits.size() == 1) at = hits[0] + d.adjust;
        else CU_LOGW("sym %s: signature matched %zu times", name.c_str(), hits.size());
    }
    if (!at) {
        // Signature missing/ambiguous: only the build the map was made from may
        // fall back to the recorded RVA (which names the final target).
        if (!exactBuild || !d.rva) return 0;
        CU_LOGI("sym %s -> rva %x (no signature hit, exact build)", name.c_str(), d.rva);
        return img.base + d.rva;
    }
    switch (d.kind) {
    case Kind::Func:   return at;
    case Kind::Call:   return hooks::rel32(at, 1, 5);
    case Kind::Global: return hooks::rel32(at, d.dispAt, d.len);
    }
    return 0;
}

} // namespace

bool load()
{
    g_map = builtin16_0_10();
    const auto& img = hooks::host();
    std::string ver = img.version;                 // e.g. 16.0.5.174
    // maps\16.0.5.json style override, also maps\<full version>.json
    std::wstring dir = dataDir() + L"\\maps";
    CreateDirectoryW(dir.c_str(), nullptr);
    std::string mm;                                 // "16.0.5" from "16.0.5.174"
    {
        unsigned a = 0, b = 0, c = 0;
        sscanf_s(ver.c_str(), "%u.%u.%u", &a, &b, &c);
        mm = std::to_string(a) + "." + std::to_string(b) + "." + std::to_string(c);
    }
    mergeJson(dir + L"\\" + widen(mm) + L".json");
    mergeJson(dir + L"\\" + widen(ver) + L".json");

    // A map is for one build: "16.0.5" (any 16.0.5.x) or a pinned "16.0.5.174".
    bool exact = (mm == g_map.build || ver == g_map.build);
    CU_LOGI("symbol map build %s, host %s (%s)", g_map.build.c_str(), ver.c_str(), exact ? "exact" : "signature-only");

    size_t ok = 0, drift = 0;
    for (auto& [name, d] : g_map.symbols) {
        uintptr_t a = resolveOne(name, d, exact);
        g_resolved[name] = a;
        if (a) {
            ++ok;
            if (exact && d.rva && a - img.base != d.rva) {
                ++drift;
                CU_LOGW("sym %s: sig -> rva %llx, map says %x", name.c_str(),
                        (unsigned long long)(a - img.base), d.rva);
            }
        } else CU_LOGE("sym %s unresolved", name.c_str());
    }
    CU_LOGI("symbols: %zu/%zu resolved", ok, g_map.symbols.size());

    // Offsets and vtable slots are only meaningful for the build they were read from.
    // A signature that still hits says nothing about a field that moved, so any other
    // build leaves them untrusted until a map declares "build" for it.
    if (!exact) {
        g_trusted = false;
        g_trustNote = "Cubase " + ver + " has no verified map (built in: " + g_map.build +
                      "; maps\\" + mm + ".json with \"build\": \"" + mm + "\" declares one)";
    } else if (drift) {
        g_trusted = false;
        g_trustNote = "Cubase " + ver + ": " + std::to_string(drift) + " symbol(s) moved against the map "
                      "(a different build under the same version number)";
    } else {
        g_trusted = true;
        g_trustNote.clear();
    }
    if (!g_trusted) CU_LOGE("offsets not trusted: %s", g_trustNote.c_str());
    return ok == g_map.symbols.size();
}

bool trusted() { return g_trusted; }
const std::string& trustNote() { return g_trustNote; }
const std::string& supportedBuild() { return g_map.build; }   // what load()'s exact compares the running build with

uintptr_t get(const char* name)
{
    auto it = g_resolved.find(name);
    return it == g_resolved.end() ? 0 : it->second;
}

int32_t off(const char* name, int32_t fallback)
{
    auto it = g_map.offsets.find(name);
    return it == g_map.offsets.end() ? fallback : it->second;
}

bool allResolved(const char* const* names, size_t n, std::string& missing)
{
    missing.clear();
    for (size_t i = 0; i < n; ++i)
        if (!get(names[i])) { if (!missing.empty()) missing += ", "; missing += names[i]; }
    return missing.empty();
}

} // namespace cucu::sym
