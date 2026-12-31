#include <windows.h>
#include <fstream>
#include <map>
#include <sstream>
#include "hooks.h"
#include "json.h"
#include "log.h"
#include "symbols.h"
#include "symbols_logic.h"
#include "symbols_scan.h"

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
    // bool backupProject(PArrangement* doc) (File > Back up Project with its dialog; the name is ours): points `doc`, the
    // window's document (not always the active project's), at the backup, writes it through saveArrangement and sets the path back, or leaves it when "Keep
    // Current Project Active" is off. Not hooked; projectdata.cpp looks for it on the stack.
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
    // uint64 (ConcurrentRingBuffer<RootValueChange>*, const RootValueChange*): every setting under a modulator goes in here (modulated_setting.cpp)
    F("Modulators::pushSetting", 0x1C14890,
      "48 8B 41 08 4C 8B D1 4C 8B 40 10 4C 8B 08 48 8B 41 08 4D 03 C8 45 33 C0 4C 3B 48 18");
    // void (IService*, IEditController*, const DeviceParamID*, double): IService vslot 42, how the audio threads put a setting in (modulated_setting.cpp)
    F("Modulators::offerSetting", 0x1C18580,
      "40 55 53 56 57 41 56 41 57 48 8D 6C 24 D1 48 81 EC 98 00 00 00 0F 29 B4 24 80 00 00 00 0F 28 F3");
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
    // UWindow* UDesktop::findWindowByModel(UDesktop*, const char* windowClass, FObject* model): the first window whose
    // controller shows `model`. Taken from the call in Cubase's own "project window of this MRoot" (0x1D18550: "UWindow",
    // MRoot.document); a sibling 0x270 further has the same bytes up to its strings.
    C("UDesktop::findWindowByModel", 0x3640D00,
      "40 53 48 83 EC 20 48 8B D9 48 85 C9 74 14 48 8B 01 48 8D 15 ? ? ? ? 41 B0 01 FF 50 38 84 C0 75 19 48 8B 0D ? ? ? ? "
      "48 85 C9 74 39 E8 ? ? ? ? 48 8B D8 48 85 C0 74 2C 4C 8B 83 88 01 00 00 48 8D 15 ? ? ? ? 48 8B 0D ? ? ? ? E8", 0x50);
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
    // tresult TrackedCallListener::notify(TrackedCallListener*, FMessage*): "Idle" runs commitIdle, then the queued jobs
    F("MixerHistory::TrackedCallListener::notify", 0x2CFCEE0,
      "40 53 55 56 57 48 83 EC 28 48 8B C2 48 8B F1 48 85 D2 0F 84 ? ? ? ? 48 8D 15 ? ? ? ?");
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
    // The interface the Edit History window brackets a jump over several rows with (+0x88 of the manager)
    G("GUndoManager::vftableBatch", 0x4791A68,
      "48 89 5C 24 18 48 89 4C 24 08 56 57 41 56 48 83 EC 20 48 8B F9 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 48 89 07 "
      "48 8D 05 ? ? ? ? 48 89 47 10 48 8D 05 ? ? ? ? 48 89 47 18 48 8D 05 ? ? ? ? 48 89 47 78 48 8D 05 ? ? ? ? 48 89 87 80 00 00 00 "
      "48 8D 05 ? ? ? ? 48 89 87 88 00 00 00", 0x54, 3, 7);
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

    // --- MixConsole channel values (cubays.exp.mixer) ---
    // Cubase's scope around an edit that must not move linked channels: int* ctor(int* savedMode) saves the mode of the
    // value synchroniser and sets 0; its dtor (0x29D3A70) is setMode(*savedMode). Callers: 0x27818A0, 0x2C40130, 0x1634500 ..
    F("MixerLinkSuspender::ctor", 0x29D32C0,
      "40 53 48 83 EC 20 48 8B D9 48 83 3D ? ? ? ? 00 75 4D E8 ? ? ? ? 84 C0 75 44 E8 ? ? ? ? 48 83 3D ? ? ? ? 00 75 30 B9 A0 00 00 00");
    // void setMode(int): 0 off, 1 Link Groups, 2 Link Groups and Q-Link
    C("MixerValueSynchronizer::setMode", 0x29DC270,
      "40 53 48 83 EC 20 48 8B D9 48 83 3D ? ? ? ? 00 75 4D E8 ? ? ? ? 84 C0 75 44 E8 ? ? ? ? 48 83 3D ? ? ? ? 00 75 30 B9 A0 00 00 00", 0x6E);
    // MixerValueSynchronizer* (made on first use): what the ctor above reads the mode from
    G("gMixerValueSynchronizer", 0x5936360,
      "40 53 48 83 EC 20 48 8B D9 48 83 3D ? ? ? ? 00 75 4D E8 ? ? ? ? 84 C0 75 44 E8 ? ? ? ? 48 83 3D ? ? ? ? 00 75 30 B9 A0 00 00 00", 0x60, 3, 7);
    // bool linksCategory(PMixerGroup*, const char* "volume" | "pan" | "mute" ..)
    F("PMixerGroup::linksCategory", 0x29D8380,
      "40 53 55 56 57 48 83 EC 48 48 8B F2 48 8B F9 48 8B 15 ? ? ? ?");
    // PSoloManager*: read where the synchroniser applies a solo to linked channels (0x29DCC80)
    G("gSoloManager", 0x551F908,
      "48 8B C4 4C 89 40 18 48 89 50 10 55 53 56 57 41 54 41 55 41 56 41 57 48 8D 68 A1 48 81 EC A8 00 00 00 0F 29 70 A8", 0xDA, 3, 7);
    // bool: Preferences > "Mute Sources when Muting Group Channels", as the mute of one channel tests it (0x29FBFA0)
    G("gMuteSourcesWithGroup", 0x551F900,
      "48 89 54 24 10 53 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 58 41 0F B6 F0", 0x16C, 2, 7);

    // --- cubays.exp.arrange: the function behind every interface slot it calls. The service starts only when the slot of
    // the class holds exactly this one (service_arrange_host.cpp). An adjust: the bytes before it make the match unique. ---
    F("LocalHostClasses::createInstance", 0x3AB8130, "48 89 5C 24 08 57 48 83 EC 20 49 8B D8 48 8B FA 48 83 3D ? ? ? ? 00 75 4D E8 ? ? ? ? 84 C0 75 44 E8 ? ? ? ? 48 83 3D ? ? ? ? 00 75 30 B9 18 00 00 00");
    F("MRoot::projectLength", 0x275DFD0, "48 81 C1 68 FF FF FF 48 8B 01 48 FF A0 E8 00 00 00");
    F("MRoot::projectTempoTrack", 0x275E2C0, "48 8B 51 68 33 C9 48 85 D2");
    F("MRoot::projectSignatureTrack", 0x275E230, "48 8B 51 70 33 C9 48 85 D2 48 8D 82 A8 01 00 00");
    F("MRoot::projectEditContext", 0x275CC40, "48 89 5C 24 10 57 48 83 EC 20 4C 8B CA 48 8B F9");
    // MEditContext* (MRoot*, MEvent*, bool anyOpenOne): one reference; false: a new one, with the list the event has now
    F("MRoot::editContext", 0x275CE40, "40 55 53 56 57 41 56 41 57 48 8D 6C 24 D1 48 81 EC 88 00 00 00 41 0F B6 D8");
    F("MRoot::sampleRate", 0x275E1E0, "48 8B 89 30 01 00 00 48 85 C9 74 06 48 8B 01 48 FF 20");      // double: of the project
    F("MEditContext::update", 0x27389D0, "4C 8B 49 30 49 3B D1");          // anchor of MContext.list only
    F("MRoot::projectCreateTrack", 0x275D0E0, "48 83 EC 28 4C 8D 91 68 FF FF FF");
    // int32 (self not used, MTrackEvent*, int32 width 2 = stereo, 6 = 5.1, bool): of an audio track that is in no project yet
    F("PProjectAccessor::setTrackWidth", 0x1A2CCE0, "48 89 5C 24 08 48 89 6C 24 18 56 57 41 56 48 81 EC C0 00 00 00 41 8B F8 48 8B DA 33 ED 89 6C 24 20 48 85 D2 0F 84");
    // int32 0 = done (IAudioTrack part, uint64 VST 3 speakers): the same for a group or FX track. Other kinds, and a track that has its
    // channel already: 1
    F("MDeviceTrackEvent::setSpeakers", 0x279DA10, "48 89 5C 24 08 57 48 81 EC 80 00 00 00 48 8B DA 48 8B F9 BA FF FF FF FF 48 8D 4C 24 20 E8 ? ? ? ? 90 48 8B D3 48 8D 4C 24 20 E8 ? ? ? ? 48 8D 8F 58 FE FF FF");
    F("MEvent::objectName", 0x166E780, "48 8B 41 E0 48 83 C1 E0 48 FF A0 B8 01 00 00");
    F("MEvent::objectSetName", 0x27488D0, "48 89 5C 24 10 48 89 6C 24 18 56 57 41 56 48 83 EC 30 49 8B F1 49 8B E8 4C 8B F2 48 8D 79 E0");
    F("MEvent::objectStart", 0x2745A70, "48 89 5C 24 08 57 48 83 EC 20 33 DB 4C 8B CA 48 89 5C 24 38 48 8B F9 48 85 D2 74 39 48 8B 02 4C 8D 44 24 38 48 8D 15 ? ? ? ? 49 8B C9 FF 10 48 8B 5C 24 38 48 85 DB 74 52 48 8B 03 48 8B CB FF 50 10 85 C0 75 09 33 DB 48 89 5C 24 38 EB 05 48 8B 5C 24 38 48 85 DB 74 32 48 8B 03 48 8D 15 ? ? ? ? 41 B0 01 48 8B CB FF 50 38 84 C0 74 1B 48 8B 03 48 8D 57 E0 48 8B CB FF 90 F0 00 00 00");
    F("MEvent::objectSetStart", 0x27486F0, "40 53 55 56 57 41 56 41 57 48 83 EC 58 0F 29 74 24 40 49 8B F9");
    F("MEvent::objectEnd", 0x2745510, "03 C3 CC CC CC CC CC CC CC CC 48 89 5C 24 08 57 48 83 EC 20 33 DB", 10);
    F("MEvent::objectSetEnd", 0x2748020, "50 49 8B E3 41 5E 5F 5E C3 CC CC 48 89 5C 24 10 48 89 6C 24 18 56 57", 11);
    F("MEvent::objectChildren", 0x2744D80, "48 83 EC 28 48 8B 41 E0 48 83 C1 E0 33 D2");
    F("MEvent::objectParent", 0x27458B0, "40 53 48 83 EC 20 48 8B 41 E0 48 8D 59 E0");
    F("MEvent::dtor", 0x27449E0, "48 89 4C 24 08 53 48 83 EC 20 48 8B D9 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 41 20 48 8B 49 28");   // of the base: every kind of event ends in it
    F("MEvent::isMuted", 0x2746340, "8B 41 30 D1 E8 24 01 C3");
    F("MEvent::isSelected", 0x2746420, "0F B6 41 30 24 01 C3 CC");
    F("MEvent::objectSetMuted", 0x2748210, "48 89 5C 24 10 48 89 6C 24 18 56 57 41 56 48 83 EC 30 49 8B F1 41 0F B6 E8 4C 8B F2 48 8D 79 E0");
    // MMidiPartEvent* (this, int32): 0 = a copy with content of its own, 1 = with an empty one, 2 = a shared copy
    F("MMidiPartEvent::clone", 0x2256230, "48 89 5C 24 08 57 48 83 EC 20 8B DA 48 8B F9 B9 28 04 00 00");
    F("MEvent::isEditLocked", 0x2745ED0, "F7 41 30 48 40 00 00 0F 95 C0");
    F("MTrackEvent::isEditLocked", 0x277E8D0, "40 53 48 83 EC 20 F6 41 78 04");
    F("MAudioTrackEvent::isEditLocked", 0x174AAC0, "40 53 48 83 EC 20 48 8B D9 E8 ? ? ? ? 84 C0 75 16");
    F("MAccessor::next", 0x2715230, "48 83 EC 28 48 8B 41 F0 48 83 C1 F0 FF 90 C8 00 00 00 33 D2 48 85 C0 48 8D 48 20");
    F("MListAccessor::first", 0x2754C20, "40 53 48 83 EC 20 48 83 79 10 00 48 8B D9 48 8B 41 18 48 8B 80 B0 00 00 00");
    F("MArrayAccessor::first", 0x2715F30, "48 89 74 24 10 57 48 83 EC 20 48 83 79 10 00 48 8D 71 F0");
    F("PProjectEdit::commit", 0x27283D0, "48 89 74 24 18 57 48 83 EC 20 48 83 79 18 00");
    F("PProjectEdit::insert", 0x27289F0, "48 89 5C 24 08 56 57 41 56 48 83 EC 30 49 8B F0 4C 8B CA");
    F("PProjectEdit::remove", 0x272BBE0, "48 89 5C 24 08 55 56 57 48 83 EC 20 49 8B F0 4C 8B CA");
    F("MMidiPartEvent::initContent", 0x2255AD0, "5C 5F 5E C3 48 89 5C 24 10 48 89 6C 24 18 56 57", 4);
    F("MMidiNote::getChannel", 0x168B480, "CC CC CC CC 0F B6 41 20 C3 CC CC CC", 4);
    F("MMidiNote::setChannel", 0x22430D0, "00 41 5F 41 5E 41 5D 41 5C 5F 5E 5D 5B C3 CC CC CC CC 48 89 5C 24 08 48 89 6C 24 10 56 57", 18);
    F("MMidiNote::getPitch", 0x1F42610, "0F B7 41 22 C3 CC CC CC");
    F("MMidiNote::setPitch", 0x2243260, "30 41 5E 5F 5E C3 CC CC CC CC CC CC CC CC CC CC CC CC CC CC 48 89 5C 24 08 48 89 6C 24 10 56 57", 20);
    F("MMidiNote::getVelocity", 0x22438F0, "48 83 EC 28 48 83 C1 28 E8 ? ? ? ? 0F B6 C0");
    F("MMidiNote::setVelocity", 0x22433E0, "40 55 53 56 57 41 56 41 57 48 8B EC 48 83 EC 78 0F 29 74 24 60 45 8B F8");
    // The value of a controller event, one double 0..1 in every kind (a pitch bend has its 14 bits in it, not in the data bytes).
    // double* (this, double* out, int32 kind); void (this, int32 kind, const double*): held to 0..1, for an event in no project
    F("MMidiEvent::value", 0x224AD30, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 01 48 8B DA 41 8B D0 41 8B F0 48 8B F9 FF 10 84 C0 74 20");
    F("MMidiEvent::setValue", 0x224F7E0, "48 89 5C 24 08 57 48 83 EC 20 48 8B 01 49 8B F8 48 8B D9 FF 10 84 C0 74 22");
    F("MTempoTrackEvent::tempoAt", 0x27739F0, "80 79 14 00 74 06 F3 0F 10 41 10");
    F("MTempoTrackEvent::secondsToPpq", 0x2776DA0, "48 8B C4 55 53 56 57 41 54 41 55 41 56 41 57 48 8D 68 A1 48 81 EC B8 00 00 00 0F 29 70 A8 0F 29 78 98 44 0F 29 40 88 44 0F 29 4C 24 70 44 0F 29 54 24 60");
    F("MTempoTrackEvent::ppqToSeconds", 0x2775940, "40 53 55 56 57 48 81 EC 88 00 00 00 0F 29 74 24 70 0F 29 7C 24 60 0F 28 F9");
    F("MTempoTrackEvent::isFixed", 0x1EF8E30, "0F B6 41 14 C3 CC CC CC");
    F("MSignatureTrackEvent::positionAt", 0x276A8B0, "48 83 EC 28 48 81 C1 58 FE FF FF 4C 8D 4C 24 30");
    F("MSignatureTrackEvent::barToPpq", 0x276ACD0, "40 53 55 56 57 41 54 41 56 41 57 48 83 EC 50 0F 29 74 24 40 0F 29 7C 24 30 0F 28 FB");
    F("GUndoManager::nextUndoAction", 0x38BD990, "48 8B 89 90 00 00 00 48 85 C9 74 07 48 8B 01 48 FF 60 08");
    F("GUndoManager::nextRedoAction", 0x38BD8F0, "48 8B 89 90 00 00 00 48 85 C9 74 10 48 8B 49 18");
    F("GUndoManager::isBlocked", 0x38BD4E0, "40 53 48 83 EC 20 48 8B D9 E8 ? ? ? ? 84 C0 75 10");
    // void (): the lists of replace commands done since the last deferred update (MRoot vslot 12 calls it), of the lanes they emptied
    // and of the groups of events they ended: only here those leave the project
    F("MReplaceCommand::forgetAll", 0x2720360, "40 53 55 56 57 41 56 48 83 EC 30 45 33 F6 48 8D 0D ? ? ? ?");
    F("UDesktop::isModal", 0x3642200, "83 B9 80 01 00 00 00 0F 9F C0");
    F("TGTransport::isPlaying", 0x2B61DD0, "83 B9 04 05 00 00 03 0F 94 C0");
    // --- cubays.exp.chain: plug-ins, slots, sends and outputs. As above: every slot is compared with its function here. ---
    // IPluginManager* (): the installed plug-ins, a static object made on first use
    F("PluginManager::instance", 0x1CB6FC0, "48 89 5C 24 20 57 48 83 EC 30 33 FF 89 7C 24 20 8B 0D ? ? ? ? 65 48 8B 04 25 58 00 00 00 BA 30 01 00 00 48 8B 04 C8 8B 04 02 39 05 ? ? ? ? 7F 7A");
    F("PluginManager::count", 0x1CB5E50, "85 D2 74 27 83 EA 01 74 15");
    F("PluginManager::find", 0x1CB7940, "41 56 48 83 EC 30 48 89 5C 24 40 48 89 6C 24 48");
    F("PluginManager::at", 0x1CB6F50, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 01 8B DA");
    F("PluginInformation::name", 0x1CC3120, "48 83 EC 38 48 8B 49 08 48 8D 54 24 20 48 83 C1 10 48 8B 01 FF 10");
    F("PluginInformation::vendor", 0x1CC37D0, "48 83 EC 38 48 8B 49 08 48 8D 54 24 20 48 83 C1 10 48 8B 01 FF 50 20");
    F("PluginInformation::subCategories", 0x15C8210, "48 8D 41 10 C3");
    F("PluginInformation::classId", 0x1CC2F50, "48 8B 49 08 48 83 C1 10 48 8B 01 48 FF 60 10");
    F("PluginInformation::isActive", 0x1CC3810, "48 8B 49 08 48 83 C1 10 48 8B 01 48 FF A0 80 00 00 00");
    F("PluginInformation::useCount", 0x1CC2E10, "40 53 48 83 EC 20 48 8B D9 E8 ? ? ? ? 48 8B 53 08 48 8B C8 4C 8B 00 48 83 C4 20");
    F("PluginInformation::atLimit", 0x1CC30E0, "40 53 48 83 EC 20 48 8B D9 48 8B 49 08 48 83 C1 10 48 8B 01 FF 50 18");
    // VstCtrlEffect* APluginSlot::setFx(APluginSlot*, const SetFxParams*): vslot 138 of an insert slot. Takes the plug-in in
    // the slot out, then makes the new one (a zero class id: none). Callers: 0x24614C0 (load), 0x245F910 and 0x2CF8340 (remove)
    F("APluginSlot::setFx", 0x1635130, "40 55 53 56 57 41 56 48 8D 6C 24 B0 48 81 EC 50 01 00 00 48 8B DA");
    // void (FolderGroupChannelServiceImpl*, PMixerChannel*): vslot 5, does not use the object. When the channel's track is a layer
    // of an instrument stack, each of the stack's layers that has an instrument gets its MIDI send of the stack (0x27BE5A0).
    F("FolderGroupChannelService::joinLayers", 0x27B5A90, "40 53 48 83 EC 60 48 8B DA 48 85 D2 74 17 48 8B 02 41 B0 01 48 8D 15 ? ? ? ? 48 8B CB FF 50 38 84 C0 75 02 33 DB 48 8B CB E8 ? ? ? ? "
        "48 8D 4C 24 20 48 89 4C 24 78 48 C7 44 24 58 00 00 00 00 48 8D 0D ? ? ? ? 48 89 4C 24 20 48 89 44 24 28 48 8D 4C 24 20 "
        "48 89 4C 24 58 48 8D 54 24 20 48 8B C8 E8 ? ? ? ? 48 8D 88 D8 01 00 00 33 D2 48 85 C0 48 0F 44 CA E8");   // slot 4 starts the same
    F("APluginSlot::getOperator", 0x163FC10, "48 8B 89 60 02 00 00 48 85 C9 74 0A");
    // bool (MTrackEvent*): Disable Track is on for the track or for a folder it is in. Callers: 0x1747790 (turning an audio
    // track on), 0x2E2F670 (the tick of the menu item)
    F("MTrackEvent::isDisabled", 0x277F130, "40 53 48 83 EC 20 80 B9 50 01 00 00 00");
    F("VstOpEffect::sideChainCount", 0x2D53B40, "8B 81 58 01 00 00 C3 CC CC CC CC CC CC CC CC CC");
    F("VstOpEffect::sideChainAt", 0x2D54450, "48 81 C1 40 01 00 00 E9 ? ? ? ? CC CC CC CC 48 89 5C 24 08");
    // The routing of a slot (Plug-in Pin Connector). Its patcher sits between the source (the signal before the slot) and the
    // plug-in. An arrangement is { const int32_t* begin, *end }: speaker numbers. The wires of one speaker are a std::list, null
    // for a speaker the arrangement does not have. Read as in Cubase's own default wiring (0x2D65800)
    F("VstOperator::inputArrangement", 0x2D57C10, "48 63 C2 48 6B C0 70 48 03 81 B0 00 00 00 C3");    // (op, int bus)
    F("VstOperator::outputArrangement", 0x2D57CC0, "48 63 C2 48 6B C0 70 48 03 81 C8 00 00 00 C3");
    F("VstOpPatcher::inputWires", 0x2D61280, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 01 48 8B DA 33 D2 48 8B F9 FF 90 E8 00 00 00");    // (op, const int* speaker)
    F("VstOpPatcher::outputWires", 0x2D61580, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 01 48 8B DA 33 D2 48 8B F9 FF 90 F0 00 00 00");
    F("VstOpPatcher::pluginOp", 0x1919820, "48 8B 81 58 02 00 00 C3 CC");
    F("VstOpPatcher::sourceOp", 0x1919830, "48 8B 81 68 02 00 00 C3 CC");
    F("VstOpWire::goesTo", 0x2D3A050, "48 39 11 75 08 44 39 41 08 0F 94 C0 C3");   // bool (wire, op, int bus)
    // VstOpBus* (VSTBusCollection*, int32_t busId): a bus or a child bus, borrowed; null: none has this number
    F("VSTBusCollection::find", 0x2C11340, "40 53 55 56 57 41 56 41 57 48 83 EC 28 48 8B 59 10 44 8B FA");
    F("VstOpBus::type", 0x19197B0, "8B 81 F8 00 00 00 C3 CC CC CC CC CC CC CC CC CC");
    F("VSTBusValue::fillMenu", 0x2C26B50, "40 53 48 83 EC 20 48 8B D9 48 8B 49 58 E8 ? ? ? ? 48 8B 53 58");
    F("UMenu::itemAt", 0x366E450, "40 53 48 83 EC 30 48 8B 49 10 44 8B C2");
    F("UMenu::asSubMenu", 0x15CFDC0, "48 8B C1 C3 CC CC CC CC CC CC CC CC CC CC CC CC 40 53 48 83 EC 30");
    F("UCommandMenuItem::getTag", 0x161C290, "8B 81 C8 00 00 00 C3 CC CC CC CC CC CC CC CC CC");
    // --- cubays.exp.automation: lanes, points and the switches Read and Write. As above: every slot is compared with its function. ---
    // IAutomationTrack* (int kind 0 volume | 1 pan | 2 mute, bool create)
    F("MAutomationNode::laneOfKind", 0x18A9390, "48 89 5C 24 18 48 89 74 24 20 57 48 83 EC 20 41 0F B6 F0 BB FF");
    // IAutomationTrack* (const char* path of the device below the channel, int tag, bool create). Neither makes a history entry
    F("MAutomationNode::laneOfPath", 0x18A9330, "40 53 55 56 57 48 83 EC 28 41 8B F8 48 8D A9 E8");
    // bool (lane): a trim curve that does something
    F("MAutomationTrackEvent::hasTrim", 0x18A7400, "48 89 5C 24 08 57 48 83 EC 40 48 8B 15 ? ? ? ? 48 8B D9 48");
    // what a lane does when it gets into its node: takes its curve type from the value
    F("MAutomationTrackEvent::attached", 0x18A0B20, "48 89 5C 24 10 48 89 6C 24 18 56 57 41 54 41 56 41 57 48 83 EC 30 48 8B F1 48 8D 54 24");
    // bool (lane, double seconds, double* out, list or null, double tolerance): Cubase's own calculation
    F("MAutomationTrackEvent::valueAt", 0x18A5870, "48 8B C4 48 89 58 08 48 89 68 10 56 57 41 54 41 56 41 57 48 81 EC 90 00 00 00");
    F("MEvent::position", 0x168B360, "F2 0F 10 41 58 C3 CC CC CC CC CC CC");
    F("MListNode::timeFormat", 0x1732040, "48 8D 41 38 C3 CC CC CC CC CC CC CC");
    F("MParamEvent::getValue", 0x18848E0, "F3 0F 10 41 20 0F 5A C0 C3 CC CC CC");
    F("MParamEvent::setValue", 0x18856F0, "0F 57 C0 66 0F 2F C1 77 ? F2 0F 10 05 ? ? ? ? F2 0F 5D C1 66 0F 5A C0 F3 0F 11");
    F("MParamEvent::isEndPoint", 0x1884B70, "0F B6 41 F2 24 01 C3 CC CC CC CC CC");
    F("MParamEvent::setEndPoint", 0x1885380, "44 8B 41 F0 41 8B C0 0F BA F0 10 41");
    // A point, of automation or a controller in a MIDI part (ICurvePoint): (Curve** curve), takes a reference of its own
    F("MParamEvent::setCurve", 0x270B890, "48 89 5C 24 08 57 48 83 EC 20 48 8B 1A 48 8B F9 48 85 DB 74 ? 48 8B 49 08 48 3B");
    // what its curve object does: its slot "type" answers 0 a line, 1 a curve, 2 a step
    F("CurvePoint::evaluator", 0x270B880, "48 8B 41 08 48 8B 40 10 C3 CC CC CC CC CC CC CC");
    // Curve** (Curve** out, int type as above): one reference. A controller event makes its line here (0x224F250)
    F("MParamEventCurve::make", 0x2711870, "48 89 5C 24 10 48 89 4C 24 08 57 48 83 EC 30 48 8B D9 C7 44 24 20 00 00 00 00 85 D2");
    // (memory of Cubase's operator new, const float[3] x, y, weight): one reference
    F("MParamEventCurveRationalBezier::ctor", 0x17149B0, "48 89 5C 24 10 48 89 4C 24 08 57 48 83 EC 20 48 8B DA 48 8B F9 48 8D 05 ? ? ? ? 48 89 01 C7 41 08 01 00 00 00 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 01 E8");
    // (memory of Cubase's operator new, MParamEvent*, list, bool keep the present value, bool the event is the command's): its undo puts the value back when the list is empty again
    F("MInsertParamEventCommand::ctor", 0x1883CC0, "48 89 5C 24 10 48 89 74 24 18 48 89 4C 24 08 57 48 83 EC 20 41 0F B6 D9 49 8B F0 48 8B");
    // (PProjectEdit*, MCommand*)
    F("PProjectEdit::addCommand", 0x2727BD0, "48 89 5C 24 10 57 48 83 EC 20 48 8B FA 48 8B D9 8B 49 20 85");
    F("BindingValue::type", 0x3A98C60, "8B 41 20 83 E0 0F C3 CC CC CC CC CC");
    F("FNode::path", 0x3AA1560, "48 89 5C 24 08 57 48 83 EC 20 48 8B D9 48 8B FA 48 8B 49 30 48 85 C9 74 ? 4C 3B C3");
    F("PDeviceNode::canAutomate", 0x2999200, "48 83 EC 28 48 8B 01 44 8B C2 45 33");
    F("VstCtrlInternalEffect::canAutomate", 0x2062CF0, "48 89 74 24 10 57 48 83 EC 20 48 8B 01 8B FA 48 8B F1 FF 90 88 04 00");
    F("ASendSlot::canAutomate", 0x1637A00, "81 FA 01 10 00 00 75 ? F6 81 58 02");
    F("PMidiChannel::canAutomate", 0x232E7E0, "48 83 EC 28 48 8B 81 F8 30 00 00 48");
    F("PDeviceNode::automationRead", 0x299C360, "48 83 EC 28 48 81 C1 18 01 00 00 48 8B 01 FF");
    F("PDeviceNode::automationWrite", 0x299C5D0, "48 83 EC 28 48 81 C1 D8 00 00 00 48");
    F("PDeviceNode::setAutomationRead", 0x299A410, "40 53 55 56 57 48 83 EC 28 48 8B D9 0F B6 EA 48 81 C1 18 01 00");
    F("PDeviceNode::setAutomationWrite", 0x299A560, "40 53 55 56 57 48 83 EC 28 48 8B D9 0F B6 EA 48 81 C1 D8 00 00");
    F("VstCtrlInternalEffect::setAutomationRead", 0x2069330, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 83 B9 B0 05 00 00 00 41 0F B6 F0 0F B6 FA 48 8B D9 74 ? 48 8B 01 FF 90 68 02 00");
    F("VstCtrlInternalEffect::setAutomationWrite", 0x20693B0, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 83 B9 B0 05 00 00 00 41 0F B6 F0 0F B6 FA 48 8B D9 74 ? 48 8B 01 FF 90 80 02 00");
    // MAutomationRecorder*, as valueAt asks it whether an empty lane has a value
    G("gAutomationRecorder", 0x54F1500, "48 8B C4 48 89 58 08 48 89 68 10 56 57 41 54 41 56 41 57 48 81 EC 90 00 00 00", 0x6F, 3, 7);
    // --- cubays.exp.audio: events, their clips and the commands no interface has. As above: every slot is compared with its function. ---
    F("MEvent::objectOffset", 0x2745390, "48 83 C4 30 5F C3 CC CC CC CC CC CC 48 89 5C 24 08 57 48 83 EC 20 33 DB 4C 8B CA 48 89 5C 24 38", 12);
    F("MEvent::objectSetOffset", 0x2747BC0, "48 83 C4 38 C3 CC CC CC CC CC CC CC CC CC CC CC CC CC CC CC 48 89 5C 24 10 48 89 6C 24 18 56 57 41 56 48 83 EC 60", 20);
    // (this, int32 0): a copy of the event that shows the same clip; of a part, with events of its own
    F("MAudioEvent::clone", 0x166FE80, "40 53 48 83 EC 20 48 8B D9 83 FA 01 75 08 33 C0 48 83 C4 20 5B C3 B9 40 01 00 00");
    F("MAudioPartEvent::clone", 0x1745800, "48 89 5C 24 08 57 48 83 EC 20 8B DA 48 8B F9 B9 78 00 00 00");
    // double (MAudioEvent*, uint8 1: not outside of the event), in the unit of the list, from the start of the clip
    F("MAudioEvent::snapPoint", 0x166E6E0, "84 D2 74 1B F2 0F 10 49 78 F2 0F 10 41 70 66 0F 2F C1");
    F("MAudioEvent::clip", 0x15F6210, "48 8B 41 48 C3 CC CC CC CC CC CC CC CC CC CC CC 8B 41 3C");
    F("MAudioEvent::ownName", 0x166D820, "40 53 48 83 EC 20 48 8B 41 68 48 8D 59 68 48 8B CB");
    F("MAudioEvent::setOwnName", 0x1671850, "48 89 5C 24 08 48 89 6C 24 10 56 57 41 56 48 83 EC 30 49 8B E8 48 8B F2");
    F("MAudioEvent::volume", 0x166DD90, "F3 0F 10 41 18 C3 CC CC CC CC CC CC CC CC CC CC 48 89 5C 24 08");
    F("MAudioEvent::setVolume", 0x16722D0, "C3 CC CC CC CC CC CC CC CC CC CC CC 4C 8B DC 53 55 56 57 48 83 EC 48 0F 29 74 24 30", 12);
    F("MAudioEvent::fadeIn", 0x166D8D0, "48 8B 81 90 00 00 00 48 85 C0 74 05 48 8B 40 10 C3 C3 CC CC CC CC CC CC CC CC CC CC CC CC CC CC 48 89 5C 24 08 57 48 83 EC 20 33 DB 4C 8B CA 48 89 5C 24 38", 32);
    F("MAudioEvent::setFadeIn", 0x1671A20, "48 89 5C 24 08 48 89 6C 24 18 56 57 41 56 48 83 EC 40 0F 29 74 24 30 4D 8B F1");
    F("MAudioEvent::fadeOut", 0x166D9E0, "48 8B 81 98 00 00 00 48 85 C0 74 05 48 8B 40 10 C3 C3 CC CC CC CC CC CC CC CC CC CC CC CC CC CC 48 89 5C 24 08 57 48 83 EC 20 33 DB 4C 8B CA 48 89 5C 24 38", 32);
    F("MAudioEvent::setFadeOut", 0x1671C90, "4C 8B DC 49 89 5B 08 49 89 6B 18 56 57 41 56 48 83 EC 60");
    F("MAudioEvent::crossfadeNext", 0x166D710, "48 83 EC 28 48 83 C1 E8 4C 8D 05 ? ? ? ? BA 43 46 4E 74");
    F("MAudioEvent::crossfadePrevious", 0x166D7F0, "48 83 EC 28 48 83 C1 E8 4C 8D 05 ? ? ? ? BA 43 46 50 76");
    // int32 (this: the earlier event, ctx, IAudioEvent2* the later one or null, edit): the marks only, not the fades
    F("MAudioEvent::setCrossfade", 0x1671390, "48 89 5C 24 08 48 89 6C 24 10 56 57 41 56 48 83 EC 40 49 8B F9");
    // double (MAudioEvent*): 1 without the attribute
    F("MAudioEvent::pitchFactor", 0x166E2C0, "40 53 48 83 EC 20 48 8D 59 28 BA 50 69 74 46 48 8B CB E8 ? ? ? ? C1 E8 1F 84 C0 74 0E");
    F("MAudioEvent::stretchFactor", 0x166E720, "40 53 48 83 EC 20 48 8D 59 28 BA 53 74 72 46 48 8B CB");
    // (memory of Cubase's operator new, MEvent*, MEditContext*, double seconds): two new events in its place
    // (memory, MEvent*, MEditContext*, double start in the unit of the list): what a drag of the start of an event makes; the end and
    // the content stay where they are
    F("MSizeStartCommand::ctor", 0x271D130, "48 89 4C 24 08 53 56 57 41 56 48 81 EC 88 00 00 00 0F 29 74 24 70 0F 29 7C 24 60 44 0F 29 44 24 50 44 0F 29 4C 24 40 0F 28 FB 4D 8B F0 48 8B DA");
    F("MEditContext::fromSeconds", 0x2731180, "48 89 5C 24 08 57 48 83 EC 30 48 8B F9 0F 29 74 24 20 48 8D 51 58 0F 28 D1");     // double (double): a position in the unit of the list
    F("MSplitCommand::ctor", 0x271D3C0, "F2 0F 11 5C 24 20 48 89 4C 24 08 53 56 57 48 83 EC 20");
    // (memory of Cubase's operator new, MAudioEvent*, MListNode* it is in, double)
    F("PAudioPitchCommand::ctor", 0x1686180, "48 89 4B 58 48 8B C3 48 83 C4 20 5B C3 CC CC CC CC CC CC CC CC CC CC CC CC 48 89 5C 24 10 48 89 74 24 18 48 89 4C 24 08 57", 25);
    C("PAudioStretchCommand::ctor", 0x1686400, "E8 ? ? ? ? 90 48 8B D0 48 8B CD E8 ? ? ? ? 4C 8D 9C 24 B0 00 00 00", 0);
    F("MSnapPointCommand::ctor", 0x1685F20, "48 8D 4F 30 E8 ? ? ? ? 90 48 8B C7 48 8B 5C 24 38 48 83 C4 20 5F C3 CC CC CC CC CC 48 89 5C 24 10 48 89 74 24 18 48 89 4C 24 08 57", 29);
    F("PAudioClip::name", 0x1649F60, "48 8D 41 18 C3 CC CC CC CC CC CC CC CC CC CC CC");
    F("PAudioClip::timeFormat", 0x1678650, "48 89 5C 24 08 57 48 83 EC 30 83 79 38 00 48 8B F9");
    F("PAudioClip::path", 0x1678710, "48 83 EC 28 48 8B 89 A8 01 00 00 48 85 C9 74 1B");
    F("PAudioClip::frames", 0x16782E0, "48 8B 89 A8 01 00 00 48 85 C9 74 0C 48 8B 41 10 48 83 C1 10 48 FF 60 48");
    F("PAudioClip::sampleRate", 0x1678770, "48 8B 89 A8 01 00 00 48 85 C9 74 0C 48 8B 41 10 48 83 C1 10 48 FF 60 40");
    F("PAudioClip::tempo", 0x16775B0, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B F9 48 81 C1 78 FE FF FF");
    // Definition::PGridDefinition* (PAudioClip*, bool make): the tempo and the bars of the clip, borrowed
    F("PAudioClip::grid", 0x1678300, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 0F B6 F2 4C 8D 05 ? ? ? ?");
    F("PAudioClip::slices", 0x1678A20, "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B F9 48 8D 15 ? ? ? ?");       // PAudioSlices* (PAudioClip*), null: not sliced
    F("PAudioClip::signature", 0x1677430, "40 53 56 57 41 56 48 83 EC 38 4D 8B F0 48 8B FA 48 8B F1");                    // bool (IAudioClip*, int32* numerator, int32* denominator)
    F("PAudioClip::lengthInBars", 0x16772C0, "48 89 5C 24 18 48 89 6C 24 20 56 57 41 56 48 83 EC 40 49 8B F0");           // bool (PAudioClip*, int32* bars, int32* beats)
    // (memory, grid, PAudioClip*, float bpm, bool the audio is stretched with it: false); (memory, PAudioClip*, int32, int32): numerator
    // and denominator, bars and beats
    C("MGridBaseTempoCommand::ctor", 0x1662A90, "E8 ? ? ? ? 90 48 8B D0 49 8B CE E8 ? ? ? ? EB 03", 0);
    C("PAudioSignatureCommand::ctor", 0x1686350, "E8 ? ? ? ? 4C 8B F0 EB 03 4C 8B F5 4C 89 74 24 78", 0);
    C("PAudioBeatsCommand::ctor", 0x1685FE0, "E8 ? ? ? ? 48 8B F8 EB 02 33 FF 48 89 7C 24 28 48 8B 5E 30", 0);
    // MInterpolator, the shape of a fade: points and a way to go through them; (memory), (point, copied): its index, -1 when one is there already
    C("MLinearInterpolator::ctor", 0x1BDD520, "E8 ? ? ? ? 48 8B F8 EB 02 33 FF 48 85 FF 0F 84 9B 00 00 00", 0);
    C("MFramedSpline::ctor", 0x1BDF3C0, "E8 ? ? ? ? 48 8B F8 EB 02 33 FF EB 71", 0);
    C("MConstrainedSpline::ctor", 0x1BDF360, "E8 ? ? ? ? 48 8B F8 EB 02 33 FF EB 48", 0);
    F("MInterpolator::add", 0x1BDBA30, "40 53 56 57 48 83 EC 20 48 8B 41 40");
    F("MLinearInterpolator::prepare", 0x1BDD810, "C7 41 40 00 00 00 00 E9 ? ? ? ?");
    F("MFramedSpline::prepare", 0x1BDFC40, "48 89 5C 24 08 57 48 83 EC 50 48 8B 01 48 8B D9 FF 50 30");
    F("MConstrainedSpline::prepare", 0x1BDF840, "40 53 48 83 EC 60 48 8B 01 48 8B D9 FF 50 30");
    // VolumeCurveDataNode*& (VolumeCurveDataNode**, MInterpolator* points of position and gain, MAudioEvent*, bool): new, with one reference
    F("VolumeCurveDataNode::fromInterpolator", 0x168A470, "48 89 5C 24 18 48 89 54 24 10 48 89 4C 24 08 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 30 4D 8B F0");
    F("VolumeCurveEvent::setEndPoint", 0x168BA30, "88 51 20 C3 CC CC CC CC CC CC CC CC CC CC CC CC");
    // (memory, MAudioEvent*, MListNode* it is in, the new one): the volume curve takes a reference, null takes it away; the fades take the caller's
    C("MVolumeCurveCommand::ctor", 0x1685F90, "E8 ? ? ? ? 90 48 8B D0 49 8B CF E8 ? ? ? ? EB 16", 0);
    C("MFadeInCurveCommand::ctor", 0x1685B70, "E8 ? ? ? ? 48 8B F0 EB 02 33 F6 EB 2A", 0);
    C("MFadeOutCurveCommand::ctor", 0x1685D00, "E8 ? ? ? ? 48 8B F0 EB 02 33 F6 48 8B 0B", 0);
    // Direct Offline Processing. Selection::Item (memory, MAudioEvent* it takes a reference on, start, length, tail in samples of the clip,
    // int 0, int64* the next id, bool read only); (MAudioEvent*, the three out): false: nothing of the clip is heard; Selection::Collection
    // (memory, vector of items it copies, most derived)
    F("ProcessItem::ctor", 0x29917C0, "48 89 5C 24 10 48 89 74 24 18 48 89 4C 24 08 57 48 83 EC 20 49 8B F9 49 8B F0 48 8B D9 48 8D 05 ? ? ? ? 48 89 01 48 89 51 08");
    F("AudioProcess::rangeOf", 0x29927B0, "48 8B C4 55 53 56 57 41 56 41 57 48 8D 68 B8 48 81 EC 18 01 00 00 0F 29 70 B8 0F 29 78 A8 4D 8B F9");
    F("AudioProcess::isEditable", 0x2993990, "40 53 48 83 EC 20 48 8B D9 48 85 C9 74 48 F7 41 30 00 40 00 00");
    F("ProcessItems::ctor", 0x29915A0, "48 89 5C 24 10 48 89 74 24 20 48 89 4C 24 08 57 48 83 EC 40 48 8B D9 45 85 C0");
    // the process list of a clip as its window shows it: (memory, ICommandQueue*, most derived), then show(vector of { PAudioEditHistory*, 1 })
    F("ProcessHistoryView::ctor", 0x294C170, "48 89 5C 24 10 48 89 4C 24 08 57 48 83 EC 20 48 8B D9 33 FF 45 85 C0 74 40");
    F("ProcessHistoryView::show", 0x294D1F0, "48 89 4C 24 08 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 68 FF FF FF 48 81 EC 98 01 00 00 4C 8B F2");
    // and to read it: (memory on the stack, PAudioEditHistory*, most derived); (this, int64 index): 0 the process is in the sound
    F("ProcessHistory::ctor", 0x29459A0, "48 89 4C 24 08 4C 8B C9 45 85 C0 74 21");
    F("ProcessHistory::state", 0x2945EE0, "48 83 EC 28 48 8B 49 30 48 85 C9 74 63");
    F("ProcessHistory::count", 0x2946240, "48 83 EC 28 48 8B 49 18 48 85 C9 74 0C");
    F("ProcessHistory::isActive", 0x2946080, "48 83 EC 28 48 8B 49 18 48 85 C9 74 27 48 83 FA FF 73 21 48 81 C1 B0 00 00 00 48 8B 01 FF 90 08 01 00 00 48 85 C0 74 0C 48 8B C8 48 83 C4 28 E9 ? ? ? ? 32 C0");
    F("ProcessHistory::at", 0x2945E20, "48 83 EC 28 48 8B 49 18 48 85 C9 74 27 48 83 FA FF 73 21 48 81 C1 B0 00 00 00 48 8B 01 FF 90 08 01 00 00 48 85 C0 74 0C 48 8B C8 48 83 C4 28 E9 ? ? ? ? 33 C0");
    F("PAudioProcessCommand::process", 0x293FDE0, "48 89 5C 24 20 55 56 57 48 81 EC B0 00 00 00");           // PAudioProcess*, borrowed
    F("PAudioProcessCommand::name", 0x293E160, "48 89 5C 24 08 57 48 83 EC 20 48 8B F9 48 8B 59 68");
    F("PAudioProcessCommand::start", 0x293E310, "40 53 48 83 EC 20 48 8B 59 68 48 85 DB 74 28");
    F("PAudioProcessCommand::length", 0x293E360, "40 53 48 83 EC 20 48 8B 59 68 48 85 DB 74 27");
    // the commands of a job: (IPtrList* out, ProcessItems*, 1 / 0, parameters, 0)
    C("AudioProcess::addCommands", 0x2942F50, "E8 ? ? ? ? 90 C7 44 24 20 01 00 00 00 48 8B C3 48 83 C4 30 5B C3 CC CC CC CC CC CC CC CC CC CC 48 89 4C 24 08 53 48 83 EC 30 48 8B D9 C7 44 24 20 00 00 00 00 4C 8B CA 45 33 C0", 0);
    F("AudioProcess::dropCommands", 0x2943270, "48 89 5C 24 20 44 88 44 24 18 48 89 4C 24 08 55 56 57 41 54 41 55 41 56 41 57 48 8B EC 48 81 EC 80 00 00 00 49 8B F9 41 0F B6 D8");
    F("ProcessSlot::dtor", 0x29128C0, "48 89 5C 24 18 48 89 4C 24 08 57 48 83 EC 20 48 8B F9 48 8B 89 58 02 00 00");
    C("FUID::ctor", 0x3B9BD80, "E8 ? ? ? ? 48 8D 0D ? ? ? ? 48 83 C4 28 E9 ? ? ? ? 48 83 EC 38 48 8D 05 ? ? ? ? 66 C7 44 24 28 04 00", 0);
    F("IPtrList::dtor", 0x3ADFD80, "48 89 4C 24 08 48 83 EC 28 48 83 C4 28 E9 ? ? ? ? CC CC CC CC CC CC CC CC CC CC CC CC CC CC 48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 48 83 79 08 00");
    F("MMacroCommand::add", 0x271FDA0, "48 8B 41 30 48 83 C1 30 48 FF A0 E0 00 00 00");                                 // takes the reference
    // shared_ptr* (out, MMacroCommand** of the row, IPtrList* the commands to run, FString* title, MRoot**); the queue runs it on a thread of its own
    F("ExecuteJob::make", 0x2911450, "48 89 4C 24 08 53 55 56 57 41 56 41 57 48 83 EC 58 49 8B E9 4D 8B F0");
    C("CommandQueue::instance", 0x293A2C0, "E8 ? ? ? ? 48 8B C8 48 83 C4 28 E9 ? ? ? ? CC CC CC CC CC CC CC CC CC CC CC 48 83 EC 28 83 3A 00", 0);
    F("CommandQueue::add", 0x2939F20, "48 89 5C 24 08 48 89 54 24 10 55 56 57 41 56 41 57 48 83 EC 30 48 8B F2 48 8B E9");     // (ICommandQueue*, shared_ptr* it empties)
    // void* (component registry, 0, category, English name, 2): one reference
    F("ComponentRegistry::create", 0x3AAB710, "40 53 48 83 EC 20 49 8B C0 48 8B DA 48 8B D0 4D 8B C1 E8 ? ? ? ? 48 85 C0");
    F("PAudioProcess::setRange", 0x295FE50, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 01 49 8B F9 49 8B D8");          // (this, PAudioClip*, start, length, tail)
    F("PAudioProcess::canRun", 0x2959270, "48 89 5C 24 08 57 48 83 EC 20 48 8B 01 48 8B FA 48 8B D9 FF 90 10 01 00 00");         // bool (this, FString* why not)
    F("InterpolatorHolder::set", 0x3ABDA60, "40 53 55 56 57 41 56 48 83 EC 50 48 8B F2 48 8B D9");                            // takes a reference of its own
    // the algorithms Time Stretch and Pitch Shift choose from: an FPresetList, and the interface a process holds one by
    G("gStretchAlgorithms", 0x54EF558, "48 8D 0D ? ? ? ? E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 48 89 44 24 30 48 8D 05 ? ? ? ? 48 89 05 ? ? ? ? 33 C9", 0, 3, 7);
    G("StretchAlgorithm.iid", 0x54EF3A0, "48 8D 15 ? ? ? ? 48 8B C8 41 FF 11 85 C0 74 07 48 89 B5 50 01 00 00", 0, 3, 7);
    F("FPresetList::count", 0x3ABA550, "40 53 55 56 57 48 83 EC 38 0F B6 EA 33 F6");
    F("FPresetList::name", 0x3ABAE10, "48 83 EC 28 E8 ? ? ? ? 48 85 C0 74 1A 48 8B 10 48 8B C8 FF 92 C8 00 00 00");
    F("FPresetList::at", 0x3ABB020, "48 83 EC 28 E8 ? ? ? ? 48 85 C0 74 09 48 8B 40 28 48 83 C4 28 C3 48 83 C4 28 C3 CC CC CC CC 40 53 55 56 57 41 56 41 57 48 83 EC 48 41 0F B6 E8");
    F("PAudioClip::channels", 0x16776D0, "48 8B 89 A8 01 00 00 48 85 C9 74 0C 48 8B 41 10 48 83 C1 10 48 FF 60 38");
    // a clip of its own for one event: (PAudioClip*): one reference; (memory, MAudioEvent*, MListNode* it is in, the new clip, false)
    F("PAudioClip::newVersion", 0x167AE30, "45 33 C9 33 D2 49 C7 C0 FF FF FF FF E9 ? ? ? ?");
    F("MAudioClipReplaceCommand::ctor", 0x1685560, "48 89 5C 24 18 48 89 4C 24 08 56 57 41 56 48 83 EC 20 49 8B F1 49 8B F8 48 8B DA 4C 8B F1 B2 01 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 49 89 06 48 8D 05 ? ? ? ? 49 89 46 10 49 89 5E 28 49 89 7E 30 49 89 76 38");
    F("MNode::useCount", 0x27331F0, "48 8B 01 45 33 C0 48 FF A0 F0 00 00 00 CC CC CC");
    F("ProjectPreferences::automationFollowsEvents", 0x2738D00, "48 83 EC 28 48 8D 0D ? ? ? ? E8 ? ? ? ? 85 C0");
    F("MListNode::at", 0x2754CE0, "48 89 5C 24 10 57 48 83 EC 20 8B FA 48 8B 01");
    F("MListNode::count", 0x2715DD0, "48 81 C1 98 00 00 00 48 8B 01 48 FF A0 D0 00 00 00");
    // IUndoManager* (MRoot*): the project's MixConsole History (a GFilteredUndoManager), made when it is missing.
    // Callers: 0x2CFB1A0 (Undo MixConsole Step), 0x2CFEF80, 0x2CFF9F0
    F("MixerHistory::undoManagerOf", 0x2CFAF50, "48 89 5C 24 18 48 89 4C 24 08 55 56 57 48 83 EC 30 48 8B F9 33 F6");
    // TrackedCallListener* (): the MixConsole History's listener, a static object. Anchored in the hook it has on its events
    C("MixerHistory::TrackedCallListener::instance", 0x2CFA230, "48 89 5C 24 10 57 48 83 EC 30 8B 1D ? ? ? ?", 0x25);
    F("GFilteredUndoManager::nextUndoAction", 0x38BFC20, "48 8B 41 68 48 85 C0 74 1A 48 8B 51 70 48 85 D2 74 11 48 8D 88 88 00 00 00 41 B0 01 48 8B 01 48 FF 60 18");
    F("GFilteredUndoManager::nextRedoAction", 0x38BFBF0, "48 8B 41 68 48 85 C0 74 1A 48 8B 51 70 48 85 D2 74 11 48 8D 88 88 00 00 00 41 B0 01 48 8B 01 48 FF 60 20");
    F("TGTransport::isRecording", 0x2B618A0, "0F B6 81 C3 04 00 00 C3");   // audio or MIDI; slot 24 is no test for it, it is true while playing
    // An object as Cubase would save it, as XML into a stream: bool (FStream*, const char* rootName, FObject*). It only calls the
    // object's store. The stream lives on our side: the constructor takes 1 (the whole object), the destructor 0 (do not free it).
    F("FObject::writeXml", 0x3B37180, "40 55 53 56 57 41 54 41 56 41 57 48 8B EC 48 83 EC 70 48 8B FA 4C 8D 3D ? ? ? ? 4C 89 7D D0 33 D2 48 89 55 D8");
    F("FMemoryStream::ctor", 0x3B3B760, "48 89 4C 24 08 53 48 83 EC 20 48 8B D9 85 D2 74 19 48 8D 05 ? ? ? ? 48 89 41 20 48 8D 05 ? ? ? ? 48 89 81 F8 00 00 00 33 D2 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 48 89 03 48 8D 05 ? ? ? ? 48 89 43 10 48 8D 05 ? ? ? ? 48 89 83 B8 00 00 00 48 8D 05 ? ? ? ? 48 89 83 C0 00 00 00 48 8B 43 20 48 63 48 04 48 8D 05 ? ? ? ? 48 89 44 19 20 48 8B 43 20 48 63 48 04 8D 91 28 FF FF FF 89 54 19 1C 33 C0 48 89 83 C8 00 00 00 48 89 83 D0 00 00 00 48 89 83 D8 00 00 00 48 89 83 E0 00 00 00 66 C7 83 E8 00 00 00 01 00");
    F("FMemoryStream::setSize", 0x3B3C1D0, "40 57 41 56 48 83 EC 28 4C 8B F2 48 8B F9");   // void (this, int64): takes memory for it, never gives any back above 0
    F("FMemoryStream::dtor", 0x3B3B940, "48 89 5C 24 10 48 89 4C 24 08 57 48 83 EC 20 8B FA 48 8B D9 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 41 10 48 8D 05 ? ? ? ? 48 89 81 B8 00 00 00 48 8D 05 ? ? ? ? 48 89 81 C0 00 00 00 48 8B 41 20 4C 63 40 04 48 8D 05 ? ? ? ? 49 89 44 08 20 48 8B 41 20 48 63 48 04 8D 91 28 FF FF FF 89 54 19 1C 80 BB E8 00 00 00 00");
    // The content a part shows, borrowed: shared copies have the same one. The slot jumps to it.
    F("MPartEvent::content", 0x1D90350, "48 8B 41 58 C3 CC CC CC CC CC CC CC CC CC CC CC 48 89 54 24 10 53 48 83 EC 30 48 8B DA C7 44 24 20");
    // int32 (MTrackEvent*): 1 without track versions, -1 for a track that cannot have any
    F("MTrackEvent::versionCount", 0x27B23F0, "40 53 48 83 EC 20 48 8B 01 48 8B D9 FF 90 60 04 00 00 84 C0 74 2A 48 8B CB E8 ? ? ? ? 48 85 C0 74 12 48 8B 10");
    // MTrackVariation* (MTrackEvent*, int32 index): makes the list for a track that has none
    F("MTrackEvent::versionAt", 0x27B2910, "48 89 5C 24 08 57 48 83 EC 20 8B DA 48 8B F9 85 D2 78 41");
    // MTrackVariation* (MTrackEvent*, int32* indexOut)
    F("MTrackEvent::activeVersion", 0x27B27F0, "48 89 74 24 20 41 56 48 83 EC 20 4C 8B F2 48 8B F1 48 85 D2 74 06");
    // int32 (track group*, int32 mode): "Duplicate Version" passes 0, "New Version" 2 (0x1F9B9C0, 0x1F9BBB0, from the key command
    // handler 0x2E257B0). Gives the ids, adds the version and switches to it, as one MCommand::pushToHistory.
    F("TrackVersions::create", 0x1F9B3F0, "48 89 5C 24 10 48 89 74 24 20 55 57 41 54 41 56 41 57 48 8D 6C 24 C9 48 81 EC D0 00 00 00");
    // bool (char* messageMade, MTrackEvent*, const char16_t* title): writes the message only while *messageMade is 0
    F("TrackVersions::mayChange", 0x1F9B350, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B D9 49 8B F0 48 8B CA");
    // (memory, MTrackEvent*, int32 index); MDeleteVariation (0x1F9AE30) makes both: a switch to a neighbour, then the removal
    F("MSwapNodesCommand::ctor", 0x27B5100, "48 89 5C 24 10 48 89 74 24 18 48 89 4C 24 08 57 48 83 EC 20 41 8B F8 48 8B DA 48 8B F1 B2 01 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 48 89 06 48 8D 05 ? ? ? ? 48 89 46 10 48 89 5E 28 89 7E 30");
    F("MRemoveTrackVariationCommand::ctor", 0x27B50A0, "48 89 5C 24 10 48 89 74 24 18 48 89 4C 24 08 57 48 83 EC 20 41 8B F8 48 8B DA 48 8B F1 B2 01 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 48 89 06 48 8D 05 ? ? ? ? 48 89 46 10 48 C7 46 28 00 00 00 00");
    // MRenameTrackVariationCommand* (): an empty one, with nothing but its name set up. Cubase fills it where it makes one
    // (0x1F9AF50 "Rename Version", 0x1F92280 the name typed in the Inspector): the track, the index, the name.
    F("MRenameTrackVariationCommand::make", 0x27B5300, "48 89 5C 24 18 57 48 83 EC 20 B9 50 00 00 00 E8 ? ? ? ? 48 8B F8 48 89 44 24 30 48 85 C0 74 4A B2 01 48 8B C8 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 48 89 07 48 8D 05 ? ? ? ? 48 89 47 10 48 8D 5F 38 48 89 5C 24 38 48 8B CB E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 48 89 03 48 8B C7 48 8B 5C 24 40 48 83 C4 20 5F C3 33 C0 48 8B 5C 24 40 48 83 C4 20 5F C3 CC CC CC CC CC CC CC CC 40 53");
    F("MDeleteVariation::run", 0x1F9AE30, "48 89 5C 24 08 55 56 57 48 83 EC 20 48 8B DA 48 8B F1 48 8B CA");
    // What Cubase's own remove (0x272ACA0) asks before it deletes a track.
    F("MTrackEvent::mayRemove", 0x277D7D0, "40 53 48 83 EC 20 48 8B D9 83 FA 01 75 0D 48 8B 01 FF 90 38 04 00 00");
    F("MDeviceTrackEvent::mayRemove", 0x279D2A0, "48 89 5C 24 08 57 48 83 EC 20 48 8B D9 8B FA 48 8B 49 50 48 85 C9 74 55 48 8B 01 FF 90 E8 00 00 00 66 83 38 00");
    F("FolderGroupService::folderOfChannel", 0x27B7870, "40 53 48 83 EC 20 48 8B DA 48 85 D2 74 7A 48 8B 02 48 8B CA FF 90 58 02 00 00");
    F("FolderGroupService::isFolderMidi", 0x27B8250, "48 8B CA E9 ? ? ? ? CC CC CC CC CC CC CC CC 4D 85 C0 0F 84 C9 00 00 00 48 89 5C 24 08");
    F("MFolderTrack::mayRemove", 0x27C6C80, "48 89 5C 24 08 57 48 83 EC 30 8B FA 48 8B D9 E8 ? ? ? ? 84 C0 0F 84 ? ? ? ? 48 8B 4B 58");   // it and every track in it
    // for a folder without a group channel: MEvent::objectSetName
    F("MFolderTrack::objectSetName", 0x27CA3D0, "48 89 5C 24 10 48 89 6C 24 18 56 57 41 55 41 56 41 57 48 83 EC 30 49 8B F9 4D 8B F8 4C 8B F2 4C 8B E9 48 8B 81 B8 01 00 00");
    // Where MRoot::projectCreateTrack goes: ITrackCreator, its only slot. For an FX, group or VCA track it sets a flag, and
    // PTrackCreator::afterEdit (0x1D22270) then takes every such track of the top level into the folders of their kinds.
    F("PTrackCreator::create", 0x1D16760, "48 89 5C 24 08 48 89 74 24 10 57 48 81 EC C0 00 00 00 49 8B D8 48 8B FA 48 8B F1 45 33 C9");
    G("gTrackCreator", 0x591D5D0, "48 83 EC 28 4C 8D 91 68 FF FF FF 48 8B 0D ? ? ? ? 48 85 C9 74 10", 11, 3, 7);
    // The folder Cubase keeps for such tracks ("Group Tracks" ..), as the Add Track dialog (0x1CDC220) and afterEdit call them:
    // MFolderTrack* (PArrangement*, int32 MDeviceTrackEvent.kind), null: none; and (.., MMacroCommand* its insertion goes into)
    F("PArrangement::folderOfKind", 0x1CF90D0, "4C 8B DC 49 89 5B 10 55 56 57 41 56 41 57 48 81 EC 90 00 00 00 8B C2 48 8B D9 33 ED");
    F("PArrangement::newFolderOfKind", 0x1CF8AC0, "48 89 5C 24 10 55 56 57 48 83 EC 40 49 8B E8 8B C2 48 8B F1 48 83 B9 08 01 00 00 00");
    // MMacroCommand* (PProjectEdit*, bool make): the steps of an edit
    // void (MTrackEvent*, part of the Track List, MMacroCommand* steps, int32 its number, const { int32 index; MTrackList* }*, uint8 0 = above,
    // 1 = below): what a drag of a track (0x1D68160) adds to its steps. MMoveTrackBeforeOrAfterCommand, the group channel of a
    // folder that leaves it, the colour of the new folder; a part other than the track's own is one step more.
    F("TrackDrag::addSteps", 0x1D67170, "4D 85 C0 0F 84 ? ? ? ? 48 89 5C 24 08 48 89 6C 24 10 56 57 41 56 48 83 EC 40 41 8B E9 49 8B F8 48 8B F2 48 8B D9");
    F("MTrackEvent::partOfList", 0x2789BC0, "48 89 5C 24 08 57 48 83 EC 20 48 8B F9 48 85 C9 0F 84 ? ? ? ? E8 ? ? ? ? 48 85 C0 74 78 48 8B 98 90 00 00 00");
    F("MTrackEvent::mayGo", 0x2781FF0, "40 53 56 57 41 56 48 83 EC 28 48 8B 02 49 8B F8 4C 8B F2 48 8B F1 48 8B 58 28");
    F("MDeviceTrackEvent::mayGo", 0x279E9E0, "48 89 5C 24 08 57 48 83 EC 20 49 8B D8 48 8B F9 E8 ? ? ? ? 84 C0 74 2B F6 87 B4 01 00 00 01");
    F("MFolderTrack::takes", 0x27C6740, "48 89 5C 24 10 57 48 83 EC 30 48 8B DA 48 8B F9 48 8B 01 FF 50 40 84 C0 0F 84 ? ? ? ? 48 85 DB 74 6F");
    F("PProjectEdit::steps", 0x2728660, "40 53 48 83 EC 20 48 8B D9 48 8B 41 28 48 85 C0 75 46 80 FA 01 75 3D");
    // IFolderGroupService*, anchored inside that remove
    G("gFolderGroupService", 0x591C0F0, "48 8B 0D ? ? ? ? 48 8B 01 49 8B D6 FF 50 18 48 85 C0 0F 85 ? ? ? ? 48 8B 0D ? ? ? ? 48 8B 01 49 8B D6 FF 50 60",
      0, 3, 7);
    // bool (): an audio device records now ("Cannot add tracks while recording" asks it)
    F("PAudioDevice::anyRecording", 0x175FA50, "48 83 EC 28 E8 ? ? ? ? 48 8B C8 48 8B 10 FF 52 30 48 8D 15 ? ? ? ? 48 8B C8 4C 8B 00 41 FF 90 50 01 00 00 48 85 C0 74 17");
    // Which tracks the project window lists: bool (MTrackEvent*), a mark in the track's attributes. The three differ only in the
    // attribute they read: taken from their calls in the function that makes the list (0x2E21ED0). Hidden: with the Visibility
    // tab, a configuration, an agent. Banned: never a row, what a folder keeps for itself or what this licence has no feature
    // for. Filtered: by the Track List's filter for track types.
    C("MTrackEvent::isHidden", 0x2749BA0,
      "48 8B 03 48 8B CB FF 90 F0 03 00 00 84 C0 74 ? 48 8B 85 A8 01 00 00 48 8D 8E A8 01 00 00 FF 50 20 84 C0 0F 84 ? ? ? ? 48 8B CB E8", 0x2C);
    C("MTrackEvent::isBanned", 0x2749B20,
      "48 8B 03 48 8B CB FF 90 F0 03 00 00 84 C0 74 ? 48 8B 85 A8 01 00 00 48 8D 8E A8 01 00 00 FF 50 20 84 C0 0F 84 ? ? ? ? 48 8B CB E8 ? ? ? ? 84 C0 0F 85 ? ? ? ? 48 8B CB E8", 0x3C);
    C("MTrackEvent::isFiltered", 0x2749B60,
      "48 8B 03 48 8B CB FF 90 F0 03 00 00 84 C0 74 ? 48 8B 85 A8 01 00 00 48 8D 8E A8 01 00 00 FF 50 20 84 C0 0F 84 ? ? ? ? 48 8B CB E8 ? ? ? ? 84 C0 0F 85 ? ? ? ? 48 8B CB E8 ? ? ? ? 84 C0 0F 85 ? ? ? ? 48 8B CB E8", 0x4C);
    // Two getters of IFolderTrack that Cubase shares with other classes; behind each, the function that follows it.
    F("MFolderTrack::groupTrack", 0x15CA610, "48 8B 41 08 C3 CC CC CC CC CC CC CC CC CC CC CC 48 8B 01 48 FF 60 18 CC CC CC CC CC CC CC CC CC 40 55 41 54 41 55 41 57 48 83 EC 18 4C 8B 6C 24 60");
    F("MFolderTrack::midiTrack", 0x15EA460, "48 8B 41 10 C3 CC CC CC CC CC CC CC CC CC CC CC 48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 41 0F B6 F8 48 8B DA 48 8B F1 48 85 D2 74 2C");
    // --- cubays.exp.chain: the order of the inserts, and where a MIDI track plays ---
    // bool (ASlotFolder* target, ASlotFolder* source, ASlot* from, ASlot* to, bool copy, bool replace, const FUID*, preset).
    // Puts the plug-in object itself into the other slot, in a MixConsole History scope of its own. Callers: 0x164A190 (a
    // plug-in dropped in the MixConsole or Inspector), 0x1CF2920, 0x1D897D0
    F("ASlotFolder::moveSlot", 0x164B590, "48 89 5C 24 08 4C 89 4C 24 20 4C 89 44 24 18 48 89 54 24 10 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 E0");
    // PPort* (registry, int32 id): a MIDI port or an instrument's input by its number, borrowed; null: none has it
    F("PortRegistry::find", 0x29E87B0, "40 53 55 56 57 48 83 EC 28 48 8B 41 10 48 8B F1 48 83 C1 10 8B EA");
    G("gPortRegistry", 0x551F850, "48 8B 03 8B 90 08 01 00 00 83 FA FF 74 5B 48 8B 0D ? ? ? ? E8", 14, 3, 7);
    // The mouse tool, whose mode is also the keys held; anchored where a MIDI track's port change asks it (0x232FFC8): 3 = every
    // selected track
    G("gMouseTool", 0x5981B00, "48 8B 0D ? ? ? ? 48 83 C1 10 48 8B 01 FF 90 98 00 00 00 49 8B 8D F8 30 00 00 83 F8 03", 0, 3, 7);
    F("PMidiChannel::valueByTag", 0x29A6DA0, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 44 8B C2");
    F("VstInstrumentChannel::valueByTag", 0x1AF1750, "48 89 5C 24 08 57 48 83 EC 20 8D 82 5F F0 FF FF");
    F("ValueProxy::target", 0x15F6210, "48 8B 41 48 C3 CC CC CC CC CC CC CC CC CC CC CC 8B 41 3C C3");
    F("PPortValue::rebuildMenu", 0x29B7B30, "48 89 5C 24 20 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 50 FF FF FF");
    F("PPort::name", 0x29B4BF0, "48 89 5C 24 08 57 48 83 EC 20 48 8B 01 48 8B FA 48 8B D9 FF 90 08 01 00 00");   // void (port, FString* out)
    // --- cubays.exp.view: selecting and showing in the project window ---
    // A list on our side: the constructor is the base class's, and every caller in Cubase puts the CmLinkedList vtable and two
    // zeros into it itself (0x232FFF5, 0x1BC3A50). It takes nothing over, and its destructor frees only its own nodes
    F("CmLinkedList::baseCtor", 0x3A8E960, "48 89 4C 24 08 48 8D 05 ? ? ? ? 48 89 01 C7 41 08 01 00 00 00 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 01 C7 41 10 00 00 00 00 33 C0");
    F("CmLinkedList::append", 0x3A8F580, "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 48 85 D2 75 0D 32 C0 48 8B 5C 24 30 48 83 C4 20 5F C3 B9 10 00 00 00");
    F("CmLinkedList::dtor", 0x3A8F950, "48 89 5C 24 10 48 89 74 24 18 48 89 4C 24 08 57 48 83 EC 20 48 8B F1 48 8D 05 ? ? ? ? 48 89 01 48 8B 59 18");
    // The project window's "Select Objects" (0x2EC20E0), as the Marker window (0x1BC3A50) and the Pool (0x281D880) send it
    F("PTrackViewList::notify", 0x2EB5740, "48 89 5C 24 08 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 90 FE FF FF 48 81 EC 70 02 00 00 4C 8B EA");
    F("MEvent::objectIsSelected", 0x161FE10, "48 8B 41 E0 48 83 C1 E0 48 FF A0 40 01 00 00 CC");
    F("MEvent::objectSelect", 0x2748590, "48 89 6C 24 18 56 57 41 56 48 83 EC 20 48 8B 41 E0");
    F("MTrackEvent::objectSelect", 0x2780A60, "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B 41 38");
    // The queue of messages for the next turn: void (queue, target, FMessage* or null) takes the ones with this id out again.
    // Anchored where a track that was selected posts "TriggerRecordEnable" (0x2781B30), which arms or disarms it (0x27818A0)
    F("PostedMessages::remove", 0x3A939F0, "40 53 55 56 57 41 54 41 55 41 56 41 57 48 81 EC 98 00 00 00 49 8B F0");
    G("gPostedMessages", 0x553C8E8, "90 C7 44 24 20 00 00 00 00 41 B1 01 4C 8B C0 48 8B D3 48 8B 0D ? ? ? ? E8 ? ? ? ? 48 8B 5C 24 48 48 83 C4 30 5F C3", 18, 3, 7);
    F("MTrackList::at", 0x2733080, "48 8B 41 58 48 83 C1 58 48 FF A0 08 01 00 00 CC");
    // The range of the Range Selection tool: void (range, TTime* start, TTime* end), as the info line reads it; bool (range, int32 row)
    F("PRangeSelection::times", 0x2E12640, "48 89 5C 24 08 57 48 83 EC 20 49 8B F8 48 8B D9 4C 8B C2 48 8D 51 28");
    F("PRangeSelection::hasRow", 0x2E13650, "F6 41 18 08 75 15 80 3D ? ? ? ? 00 75 0C 48 81 C1 90 00 00 00");
    F("TTime::valueIn", 0x2B28B60, "48 8B C1 48 83 C1 18 F2 0F 10 50 10 E9");              // double (time, domain)
    // How Cubase reads "Track Selection Follows Event Selection" where it acts on it (0x2EC3020): const Path& (); a copy of a
    // Path into room of ours; bool (that copy, bool when nothing is set), which also ends the copy
    C("Preferences::Path::trackFollowsEvents", 0x2EC7300, "E8 ? ? ? ? 48 8B D0 48 8D 4C 24 30 E8 ? ? ? ? 90 33 D2 48 8B C8 E8 ? ? ? ? 84 C0 0F 84 ? ? ? ? 80 BB 08 04 00 00 00", 0);
    C("Preferences::Path::copy", 0x16513E0, "E8 ? ? ? ? 48 8B D0 48 8D 4C 24 30 E8 ? ? ? ? 90 33 D2 48 8B C8 E8 ? ? ? ? 84 C0 0F 84 ? ? ? ? 80 BB 08 04 00 00 00", 13);
    C("Preferences::readBool", 0x1673D50, "E8 ? ? ? ? 48 8B D0 48 8D 4C 24 30 E8 ? ? ? ? 90 33 D2 48 8B C8 E8 ? ? ? ? 84 C0 0F 84 ? ? ? ? 80 BB 08 04 00 00 00", 24);
    F("MRoot::projectWindow", 0x275E0C0, "48 83 EC 28 4C 8B C1 48 8B 0D ? ? ? ? 48 85 C9");
    F("SkiProjectController::scrollToTrack", 0x1D26CC0, "48 8B 49 18 48 85 C9 74 0E 48 81 C1 80 01 00 00 48 8B 01 48 FF 60 20");
    F("PTimeEditController::visibleRange", 0x2E05810, "48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 49 8B F0 48 8B EA");
    // bool (controller, const TTime* start, const TTime* end, bool sync, bool room, int64, bool noClamp), and before it the present
    // view goes into the zoom history. Caller of both: 0x2DD5600 (Zoom to Selection, Zoom to Event)
    F("PTimeEditController::zoomToRange", 0x2E0E920, "40 55 53 56 57 48 8D 6C 24 D9 48 81 EC B8 00 00 00");
    F("PTimeEditController::pushZoom", 0x2E0A630, "40 53 55 56 57 48 83 EC 28 48 8B E9 48 83 B9 B0 03 00 00 00");
    // What the window's zoom does to move along the time (Caller: PTimeEditController::zoomToRange): bool (converter, const TTime*,
    // int32* pixel); the position of the time scroll bar is a UScrollValue, set and told through its control interface
    F("TimeConverter::timeToPixel", 0x2E52CB0, "40 53 48 83 EC 20 49 8B D8 4C 8D 44 24 40");
    F("PTimeEditController::updateViews", 0x2E0D720, "40 53 56 57 41 56 48 81 EC 98 00 00 00 0F B6 F2 4C 8B F1");
    F("UScrollValue::change", 0x2B33E70, "40 53 48 83 EC 20 48 8B 41 F0 48 8D 59 F0 48 8B CB FF 90 D8 00 00 00 48 8B 03 48 8B");
    F("TTime::ctor", 0x2B28010, "48 89 4C 24 08 53 48 83 EC 20 48 8B D9 48 8D 05 ? ? ? ? 48 89 01 C7 41 08 01 00 00 00 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 01 F2 0F 11 51 10");
    F("TTime::dtor", 0x2B285E0, "48 89 4C 24 08 53 48 83 EC 20 48 8B D9 48 8D 05 ? ? ? ? 48 89 01 8B 41 18");
    G("gSecondsDomain", 0x5520160, "41 0F 5C F0 0F 28 D6 48 8B D3 48 8D 0D ? ? ? ? E8 ? ? ? ? F2 0F 5C F8 33 DB", 10, 3, 7);
    // bool (provider, const std::vector<std::string>* path): opens the zone on that tab; is it open. Caller: 0x2A43B60
    F("ProjectZones::show", 0x1DA4720, "48 89 5C 24 08 57 48 83 EC 20 4C 8B 02 48 8B FA");
    F("ProjectZones::isShown", 0x1DA3EA0, "40 53 48 83 EC 20 48 8B DA 48 8B D1 4C 8B 03 48 8B 43 08");
    // bool "Editor Content Follows Event Selection", anchored in the button for it
    G("gEditorFollowsSelection", 0x552EED9, "33 D2 38 15 ? ? ? ? 0F 94 C2 FF 90 D8 00 00 00 48 8B 5C 24 48", 2, 2, 6);
    // --- cubays.exp.time: Cubase's own work on a stretch of the song. As above: every slot is compared with its function. ---
    // void (MRoot*, action*, bool with contexts, bool the global tracks too): the action visits every track, what is in folders and
    // the automation. Callers: IProjectEdit's insertTime 0x2728C00 and deleteTime 0x27280D0, Insert Silence 0x2EAC9E0
    F("MRoot::visitTracks", 0x2763040, "40 55 53 56 57 48 8D AC 24 18 FF FF FF 48 81 EC E8 01 00 00 41 0F B6 F1");
    // bool (action*, MContext* of a track): puts the commands for this list into the action's preparer; 0: something is locked
    F("MInsertTimeAction::act", 0x273AFA0, "48 89 5C 24 20 57 48 81 EC A0 00 00 00 48 8B DA");
    F("MDeleteTimeAction::act", 0x273AF10, "48 89 5C 24 08 57 48 83 EC 50 80 79 21 00");
    // int32 (IProjectEdit*, IProject*, double start, double end, MTransferMatrix** out): Global Copy without the clipboard, one reference
    F("PProjectEdit::createTransfer", 0x2727F50, "40 53 48 83 EC 50 33 DB 0F 29 74 24 40");
    // int32 (IProjectEdit*, IProject*, MTransferMatrix*, double at, uint32 flags): 0 lays it over what is there
    F("PProjectEdit::insertTransfer", 0x2728830, "48 89 5C 24 08 48 89 6C 24 18 56 57 41 56 48 83 EC 50 0F 29 74 24 40 0F 28 F3 49 8B F0");
    // The same for single tracks, as those two do it for each: 0x275C8D0 and 0x2760160 (its first branch)
    F("MContext::ofRoot", 0x272D410, "48 89 5C 24 18 48 89 4C 24 08 55 56 57 41 56 41 57 48 83 EC 50 48 8B FA");       // (memory, MRoot*)
    F("MContext::dtor", 0x272DA70, "48 89 4C 24 08 53 48 83 EC 20 48 8B D9 48 8D 05 ? ? ? ? 48 89 01 48 8B 89 D8 00 00 00");
    F("MContext::editMethods", 0x272E7F0, "48 8B 49 28 48 85 C9 74 0A 48 8B 01 48 FF A0 A8 02 00 00");     // MEditMethods* of what the context is of
    F("MTransferMatrix::ctor", 0x278A9A0, "48 89 4C 24 08 53 55 56 57 48 83 EC 48 48 8B F9 48 8D 05 ? ? ? ? 48 89 01 BD 01 00 00 00");
    F("MTransferMatrix::setRange", 0x278C680, "48 89 5C 24 08 57 48 83 EC 40 0F 29 74 24 30 48 8D 99 E8 00 00 00");    // (this, double start, double end, MContext* of the root)
    F("MTransferMatrix::add", 0x278B490, "48 83 C1 38 E9 ? ? ? ? CC CC CC CC CC CC CC 48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30");    // (this, MTransferTrack*): owns it
    F("MTransferRange::moveTo", 0x278C2F0, "48 89 5C 24 08 57 48 83 EC 30 48 8B D9 0F 29 74 24 20 48 83 C1 20");       // (range, double seconds, MContext* of the root)
    // MTransferTrack* (methods, MContext*, double start, double length, uint32 flags, int32 2, links*), null: nothing there
    F("MEditMethods::createTransfer", 0x2739090, "48 8B C4 48 89 48 08 55 53 56 57 41 54 41 55 41 56 41 57 48 8D A8 78 FE FF FF");
    F("MAudioEditMethods::createTransfer", 0x17281D0, "40 53 55 56 57 48 83 EC 58 48 8B EA 44 8B 84 24 A0 00 00 00");
    // bool (methods, preparer, MContext*, MTransferTrack*, range, uint32 flags, int32 2, links*)
    F("MEditMethods::insertTransfer", 0x2739BB0, "48 8B C4 4C 89 48 20 4C 89 40 18 48 89 50 10 48 89 48 08 55 53 56 57 41 54 41 55 41 56 41 57 48 8D A8 B8 FC FF FF");
    // bool (methods, preparer, CmLinkedList* events, MContext* of their track, bool 0): Glue, one event for all of them (0x2EAA3C0)
    F("MEditMethods::glue", 0x273BD70, "40 53 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 38 4D 8B E1 4D 8B F0 4C 8B EA");
    // MProjectLengthCommand* (): root and length are the caller's to fill in, as the Arranger's Flatten does (0x1C95760)
    F("MProjectLengthCommand::create", 0x1C940D0,
      "40 53 48 83 EC 20 B9 38 00 00 00 E8 ? ? ? ? 48 8B D8 48 89 44 24 30 48 85 C0 74 29 B2 01 48 8B C8 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 48 89 03 "
      "48 8D 05 ? ? ? ? 48 89 43 10 48 8B C3 48 83 C4 20 5B C3 33 C0 48 83 C4 20 5B C3 CC CC 48 89 5C 24 18 55");
    F("MProjectLengthCommand::doIt", 0x1C92630, "40 53 48 83 EC 30 48 8B D9 0F 29 74 24 20 48 8B 49 28 48 8B 01");
    // --- cubays.exp.song: the function behind every interface slot it calls (service_song_host.cpp), checked as those of
    // cubays.exp.arrange. Positions of the transport are double, in seconds. ---
    F("TransportDevice::start", 0x2B54F10, "40 53 48 83 EC 20 48 8B D9 48 8B 89 18 2E 00 00");
    F("TransportDevice::stop", 0x2B54F80, "48 81 C1 40 FD FF FF 33 D2");
    F("TransportDevice::isPlaying", 0x2B4B110, "0F B6 81 90 2A 00 00 C3");
    F("TransportDevice::setPosition", 0x2B54260, "48 89 5C 24 08 48 89 74 24 10 57 48 81 EC 80 00 00 00 48 8D B9 40 FD FF FF");
    F("TransportDevice::getCursor", 0x2B47470, "48 81 C1 20 2B 00 00 48 8D 15 ? ? ? ?");
    F("TransportDevice::setLocators", 0x2B53830, "48 89 5C 24 08 57 48 81 EC 90 00 00 00 0F 29 B4 24 80 00 00 00 0F 28 F1 48 8B F9");
    F("TransportDevice::getLeftLocator", 0x2B47530, "48 81 C1 60 1F 00 00 48 8D 15 ? ? ? ?");
    F("TransportDevice::getRightLocator", 0x2B48DF0, "48 81 C1 20 20 00 00 48 8D 15 ? ? ? ?");
    F("TransportDevice::setCycle", 0x2B538C0, "80 B9 B0 05 00 00 00 74 04");
    F("TransportDevice::isCycle", 0x2B4AF30, "48 83 EC 28 48 83 B9 30 2E 00 00 00");
    F("MTempoTrackEvent::setFixedTempo", 0x27757D0, "48 89 5C 24 08 57 48 83 EC 30 0F 29 74 24 20 0F 28 F1 48 8B D9 B9 38 00 00 00");
    F("MTempoTrackEvent::getFixedTempo", 0x18848B0, "F3 0F 10 41 10 C3 CC CC CC CC CC CC CC CC CC CC F3 0F 10 41 60");
    F("MTempoEvent::getBpm", 0x2773A50, "F2 0F 10 0D ? ? ? ? F3 0F 10 41 08");
    F("MTempoEvent::setBpm", 0x2777A50, "5D 41 5C 5F 5E 5D 5B C3 4C 8B DC 53 55 56 57 48 83 EC 48 0F 29 74 24 30 0F 28 F2 48 8B F2 48 8B E9 33 FF 49 89 7B 20", 8);
    F("MTimeSignatureEvent::getNumerator", 0x276B5E0, "0F B7 41 10 C3 CC CC CC");
    F("MTimeSignatureEvent::getDenominator", 0x276AE90, "0F B7 41 12 C3 CC CC CC");
    F("MTimeSignatureEvent::setSignature", 0x276EF20, "40 53 55 56 57 41 56 41 57 48 83 EC 58 45 0F B7 F1");
    F("ProjectPluginHost::request", 0x1DD2050, "48 89 5C 24 08 48 89 54 24 10 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 D9 48 81 EC F0 00 00 00 4D 8B E9");
    // An audio file in the Pool and as an event (service_song_clip.cpp), as Render in Place and Import Audio File do it.
    F("FNPath::ctor", 0x3B145F0, "48 89 5C 24 10 48 89 4C 24 08 57 48 83 EC 20 8B DA 48 8B F9 45 33 C9");      // FNPath* (memory of Cubase's operator new, uint16 type)
    F("FPath::setPath", 0x3B1EAD0, "48 89 5C 24 18 55 56 57 48 83 EC 20 66 44 89 81 C2 00 00 00");      // (this, const char16_t* whole, uint16 type)
    // One reference on an object of that class made from another one, null: none can be. The converters behind the pointer
    G("gClassConverter", 0x552F328, "48 8B D7 48 8B 0D ? ? ? ? E8 ? ? ? ? 4C 8B F8 48 89 84 24 90 01 00 00", 3, 3, 7);
    F("ClassConverter::convert", 0x36B38D0, "40 53 55 56 57 41 56 48 83 EC 20 48 8B 41 10 48 8D 79 10");
    F("MRoot::pool", 0x275DF90, "48 8B 81 80 01 00 00 48 8B 80 10 01 00 00 C3 CC");                       // PPool*, borrowed
    // PMediaDescriptor* (PPool*, FNPath* or PMediaDescriptor*, bool as it is, ImportSettings*): the one that is in the Pool then
    F("PPool::importOne", 0x2801010, "40 53 55 56 57 48 83 EC 78 49 8B F9 41 0F B6 F0");
    // What New Version in the Pool does: PAudioClip* (const PAudioClip*), one reference; PMediaDescriptor* (PPool*, it, GTreeEntry* folder
    // or null), which takes that reference and gives the clip a version number
    F("PAudioClip::clone", 0x1675E90, "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B F9 33 F6 B9 D8 01 00 00");
    F("PPool::add", 0x27FBF50, "40 53 55 56 57 48 83 EC 38 49 8B D8 48 8B FA 48 8B F1");
    // Follow Tempo of a clip in the Pool: bool (PAudioClip*, MMacroCommand* its steps go into, bool on)
    F("PAudioClip::setFollowTempo", 0x1818710, "48 8B C4 48 89 58 18 48 89 50 10 48 89 48 08 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 A0");
    F("MMacroCommand::ctor", 0x271BAB0, "48 89 5C 24 18 48 89 74 24 20 48 89 4C 24 08 57 48 83 EC 20 48 8B F9 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 48 89 07 48 8D 05 ? ? ? ? 48 89 47 10 33 C0");
    // MAudioEvent* (self not used, MEditContext* of the track, PAudioClip*, double seconds): one reference, in no project yet
    F("MAudioEditMethods::newEvent", 0x1727620, "48 8B C4 48 89 58 08 48 89 68 10 F2 0F 11 58 20");
    // MEvent's priority, int32: of two that overlap, the higher one is heard. Each class has it in another place: only through its slot.
    F("MAudioEvent::priority", 0x166E320, "8B 81 80 00 00 00 C3 CC CC CC CC CC CC CC CC CC");
    F("MAudioEvent::setPriority", 0x16728A0, "89 91 80 00 00 00 C3 CC CC CC CC CC CC CC CC CC");
    F("MAudioPartEvent::priority", 0x161C2A0, "8B 41 70 C3 CC CC CC CC CC CC CC CC CC CC CC CC 48 89 54 24 10");
    F("MAudioPartEvent::setPriority", 0x1745C30, "89 51 70 C3 CC CC CC CC CC CC CC CC CC CC CC CC");
    F("MListNode::nextPriority", 0x2733480, "48 89 5C 24 08 57 48 83 EC 20 33 DB 48 8B F9 F6 41 50 20 74 2C 48 8B 15 ? ? ? ? 48 83 C1 10 E8 ? ? ? ? "
        "48 85 C0 74 13 48 8B C8 E8 ? ? ? ? 48 8B D8 48 3D FF FF FF 3F");                                // int32 (): above every event in the list
    // --- cubays.exp.backdrop: a picture between the grid and the events of the arrange area and the Key Editor ---
    // uint64 drawGrid(view, GTK::PortDevice*, const int32 dirty[4]) (vslot 160): what lies behind the events. The second
    // one is MMidiViewer's, four editors share it
    F("PTrackViewList::drawGrid", 0x2EA3B60, "40 55 56 57 48 83 EC 40 48 8B 01 49 8B E8 48 8B F2 48 8B F9 FF 90 E8 04 00 00");
    F("PMidiViewer::drawGrid", 0x21785A0, "40 53 55 56 57 41 56 41 57 48 83 EC 38 4D 8B F0 48 8B F2 48 8B F9 E8");
    F("PTrackViewList::dtor", 0x2E9CD80, "48 89 5C 24 08 57 48 83 EC 20 8B DA 48 8B F9 E8 6C F5 FF FF F6 C3 01 74 0D BA 10 04 00 00");
    // void update(scrollView, sender, int32 msg): moves the content at msg 1, a scroll of any origin
    F("UScrollView::update", 0x361B570, "48 8B C4 48 89 58 10 48 89 70 18 55 57 41 54 41 55 41 56 48 8D 6C 24 80 48 81 EC 80 01 00 00");
    // UScrollView* (view, uint32 levels): the one it lies in, looking so many parents up
    F("UView::findScrollView", 0x35D5E40, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 59 20 33 FF 8B F2");
    // bool (view, int32 out[4]): what is on the screen, in the view's own coordinates; false: nothing
    F("UView::getVisibleRect", 0x35D6150, "40 53 48 83 EC 30 48 8B DA 48 8D 54 24 20 E8 ? ? ? ? 48 8B CB 0F 10 00 0F 11 03 E8 ? ? ? ? 34 01");
    // double* (view, double point[2]): from the view's coordinates to its window's, in place
    F("UView::toWindow", 0x35D23E0, "40 53 48 83 EC 30 48 8B 01 48 8B DA 0F 57 C0 48 8D 54 24 20 0F 11 44 24 20 FF 90 18 03 00 00 0F 10 4C 24 20");
    // on the port's IDevice: double (); void (GTK::Bitmap*, const int32 src[4], const int32 dst[4], uint8 alpha)
    F("PortDevice::getScale", 0x38FC450, "48 8B 51 A8 48 8B 42 08 48 83 C2 08 48 63 48 08 48 03 CA 48 8B 01 48 FF A0 F8 00 00 00");
    F("PortDevice::alphaBlend", 0x38FBF10, "4C 8B 51 A8 49 8B 42 08 49 83 C2 08 48 63 48 08 0F B6 44 24 28 49 03 CA 88 44 24 28 4C 8B 11 49 FF A2 E0 00 00 00");
    C("GTK::bitmapFactory", 0x3908900, "E8 ? ? ? ? 4C 8B C0 48 85 C0 0F 84 ? ? ? ? 8B 0B 85 C9 0F 8E", 0);   // IBitmapFactory* (), borrowed
    // GTK::Bitmap* (memory, IBitmap*, double scale): takes a reference of its own
    F("GTK::Bitmap::ctor", 0x3902A90, "48 89 5C 24 18 48 89 4C 24 08 57 48 83 EC 30 0F 29 74 24 20 0F 28 F2 48 8B DA");
    F("GTK::Bitmap::dtor", 0x39034C0, "48 89 4C 24 08 53 48 83 EC 20 48 8B D9 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 01 48 8B 49 08 48 85 C9 74 0A 48 8B 01 BA 01 00");

    // --- cubays.exp.marks: frames around events (MEventViewer::drawEvent, above) and rows of the Track List ---
    // bool (row, .., .., ..) (vslot 26), one function for all six classes: the controls of the row, then what lies over them
    // (the grey of a disabled track, the line below), painted through a port of its own
    F("PTrackControls::draw", 0x2E301D0, "40 55 53 56 57 41 56 48 8D 6C 24 D0 48 81 EC 30 01 00 00 48 8B F9 C7 44 24 20 00 00 00");
    F("PTrackListEntry::controls", 0x2E24480, "48 89 5C 24 08 57 48 83 EC 30 48 83 C1 28 48 8B 01 FF 90 38 01 00 00 48 8B D8 48 89 44 24 20 48 85 C0 74 43 48");   // PTrackControls* (entry), null: none
    // GTK::PortDevice* (memory, IDeviceClient*, int32 1); the end of one is asked with its last sub-object
    F("PortDevice::ctor", 0x38FBC60, "48 89 54 24 10 48 89 4C 24 08 53 48 83 EC 30 48 8B D9 48 89 4C 24 20 48 8D 44 24 48 48 89 44 24 28 45 8B C8 4C 8D 44 24 20 E8");
    F("PortDevice::dtor", 0x38FBCF0, "48 89 5C 24 10 48 89 74 24 18 48 89 4C 24 08 57 48 83 EC 40 48 8B F9 48 8D 59 88 48 8D 05 ? ? ? ? 48");
    F("PortDevice::drawDevice", 0x38FBED0, "4C 8B 41 A8 4D 85 C0 74 19 49 8B 40 08 49 83 C0 08 48 63 48 08 49 03 C8 48 8B 01 48 FF A0 40");   // Graphics::IDrawDevice* (on the port's IDevice, int32 7)

    // The zeroed line style (flat ends, no dashes) Cubase gives to IDrawDevice::setStyle before its own lines
    G("gPlainLineStyle", 0x45A2FD0, "48 8B 07 F2 0F 10 4B 20 48 8B CF FF 50 ? 48 8B 07 48 8D 15 ? ? ? ? 48 8B CF FF 50 ? 83 7B 40 03", 17, 3, 7);

    // --- cubays.exp.mixdown: Cubase's own Export Audio Mixdown (service_mixdown_host.cpp) ---
    // uint32 (vector<{IJob*, int32}>*, DoExportParameters*, IAudioExporter*): 0 done, 1 not or cancelled, 2 a bad job, 4 no such channel.
    // Comes back when all is written; takes messages meanwhile
    F("AudioExport::run", 0x1A7A420, "48 89 5C 24 10 48 89 74 24 18 55 57 41 54 41 56 41 57 48 8B EC 48 83 EC 70 4D 8B E0");
    // The settings, as the export window has them. (memory, int 1); the setters: (this, FString by value, value or bool)
    F("AudioExportModel::ctor", 0x1A61730, "48 89 4C 24 08 53 55 56 57 48 83 EC 68 48 8B F9 33 ED");
    F("AudioExportModel::setFolder", 0x1A7E5C0, "48 89 54 24 10 53 57 48 83 EC 38 48 8B FA 48 8B D9 48 83 C1 38");
    F("AudioExportModel::setName", 0x1A7E550, "48 89 54 24 10 53 57 48 83 EC 38 48 8B FA 48 8B D9 48 83 C1 50");
    F("AudioExportModel::setFileType", 0x1A7E420, "48 89 54 24 10 53 57 48 83 EC 38 48 8B FA 48 8B D9 48 83 E9 80");   // "wav"
    F("AudioExportModel::addChannel", 0x1A7D9B0, "48 89 54 24 10 53 55 56 57 48 83 EC 38 48 8B F2 48 8B E9 48 8B B9 C0 00 00 00");   // FNode::path from the VST mixer
    F("AudioExportModel::setMultiple", 0x1A7E7E0, "4C 8B DC 48 83 EC 28 49 8D 43 10 88 51 18");
    F("AudioExportModel::setEffects", 0x1A7EB20, "4C 8B DC 48 83 EC 28 49 8D 43 10 89 91 B4 00 00 00");   // CuMixdownEffects
    F("AudioExportModel::setDepth", 0x1A7E260, "4C 8B DC 48 83 EC 28 49 8D 43 10 89 91 E0 00 00 00");   // 2 = 16 bit, 3 = 24 bit, 5 = 32 bit float
    F("AudioExportModel::setRate", 0x1A7EA80, "4C 8B DC 48 83 EC 28 49 8D 43 08 F2 0F 11 89 D8 00 00 00");   // double
    F("AudioExportModel::setOwnFormat", 0x1A7EAD0, "4C 8B DC 48 83 EC 28 49 8D 43 10 88 51 1D");   // bool: depth and rate of the model, not those of the encoder
    // IJob** (IJob** out, AudioExportModel** (its reference goes over), std::function* run at the end)
    F("AudioExportJob::make", 0x1A7B400, "4C 89 44 24 18 48 89 54 24 10 48 89 4C 24 08 53 55 56 57 41 56 48 81 EC 80 00 00 00");
    F("DoExportParameters::ctor", 0x1A619D0, "48 89 5C 24 20 48 89 4C 24 08 57 48 83 EC 20 48 8B D9 33 FF 45 85 C0 74 19");   // (memory, model, int 1)
    F("ProgressUIHandler::ctor", 0x1A62440, "48 89 4C 24 08 53 55 56 57 41 54 41 56 41 57 48 83 EC 30 48 8B F9 45 33 FF");   // (memory, int 1)
    F("ProgressUIHandler::open", 0x1AA1BB0, "40 53 55 56 57 41 56 41 57 48 83 EC 28 4D 8B F0 8B EA");   // (this, 1 = with its window, null)
    F("ProgressUIHandler::close", 0x1AA1AB0, "40 53 48 83 EC 20 48 8B D9 48 8B 49 28 48 85 C9 74 0D E8 ? ? ? ? 48 C7 43 28 00 00 00 00 BA 03 00 00 00");
    F("PAudioExport::ctor", 0x1A56C00, "48 89 4C 24 08 53 56 57 48 83 EC 30 48 8B F9 48 8D 05 ? ? ? ? 48 89 01 C7 41 08 01 00 00 00 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 41 10 48 8D 05 ? ? ? ? 48 89 41 18 33 F6");
    // void* (unused, VSTChannel*, model): the channel a file takes its sound from, by the effects mode of the model
    F("PAudioExport::sourceOf", 0x1A592B0, "48 89 5C 24 08 57 48 83 EC 30 49 8B D8 48 8B FA 48 8B 15 ? ? ? ?");
    // ASpeakerArrangementValue* (out, that channel, bool dry): one number for each audio channel of the file, as a std::vector at +0
    F("PAudioExport::speakersOf", 0x1A593C0, "48 89 4C 24 08 53 48 83 EC 30 48 8B D9 C7 44 24 20 00 00 00 00 45 84 C0");
    F("SpeakerArrangement::dtor", 0x1612DB0, "48 89 5C 24 18 48 89 74 24 20 48 89 4C 24 08 57 48 83 EC 20 48 8B D9 48 8D 79 18");
    // (this, .., bool wait, ..): `wait` = Sleep(1000) whenever the audio engine is stopped for the render (0x2D17F20); Render in Place asks for none
    F("RenderOptions::ctor", 0x2D1C810, "48 8B 44 24 30 48 89 41 08 0F B6 44 24 28");
    F("CmList::at", 0x3A8F6F0, "85 D2 78 21 3B 51 10 7D 1C 48 8B 41 18");   // void* (list, int32)
    // Alert::dialog asks slot 1 of what is in here; null until it has made Cubase's own
    G("gAlertProvider", 0x59AC3F0, "40 57 48 83 EC 20 0F B6 C1 48 8B 0D ? ? ? ? 48 85 C9 74 10 84 C0 75 0C 48 8B 01 48 83 C4 20 5F 48 FF 60 08"
      " 8B 0D ? ? ? ? 65 48 8B 04 25 58 00 00 00 BA 30 01 00 00 48 8B 04 C8 48 8D 3D 4C FE FF FF", 9, 3, 7);

    // --- cubays.exp.commands (service_commands_host.cpp) ---
    // int (ICommandManager*, GCommand*, int 0): what a bound key press runs. -1: Cubase does not run it now, 0: nothing took it. A
    // macro runs its commands in order as one row of the Edit History, not while a dialog is open
    F("GCommandManager::execute", 0x36856B0, "40 53 56 57 48 83 EC 30 41 8B D8 48 8B F2 48 8B F9 48 85 D2 75 0D");
    // bool (GCommand*, FMessage* or null): sends "CanInterpret" to whoever would get the command. A macro asks its first command
    F("GCommand::canExecute", 0x3633B40, "48 89 5C 24 08 48 89 74 24 10 57 48 81 EC E0 00 00 00 48 8B F2 48 8B F9 48 83 C1 28");
    F("GMacroCommand::canExecute", 0x3633BF0, "48 83 B9 A0 00 00 00 08 72 1B 48 8B 81 98 00 00 00 48 8B 08");

    // --- cubays.exp.history: what the rows of both histories are about (service_history_host.cpp) ---
    // bool (filter, GAction*): does the MixConsole History show the row. Slot 1 of the filter behind MixerHistory::undoManagerOf
    F("GDeviceActionFilter::accepts", 0x2CFF710, "48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 85 D2 0F 84 ? ? ? ? 48 8B 02 41 B0 01 48 8D 15 ? ? ? ? 48 8B CB FF 50 38 84 C0 74 73");
    // bool (GAction*, FString& out): the text of the Details column, put together from what its targets say of themselves
    F("GAction::getDescription", 0x35E5840, "40 53 55 56 57 41 56 48 83 EC 40 48 8B DA 48 8B F9 48 81 C1 90 00 00 00");
    // void (MCommand*, CmContainer* lists, CmContainer* events): what the command works on. One function for each layout of the
    // members, so the function in the slot says which layout the object has.
    F("MCommand::collectOne", 0x16812F0, "48 89 5C 24 08 57 48 83 EC 20 49 8B D8 4C 8B C2 48 8B F9 48 85 D2 74 10 48 8B 02 48 8B 51 30 49 8B C8 FF 90 E0 00 00 00 48 85 DB 74 10 48 8B 03 48 8B CB 48 8B 57 28 FF 90 E0 00 00 00 48 8B 5C 24 30 48 83 C4 20 5F C3 CC CC CC CC CC CC CC CC 48 89 5C 24 08");
    F("MInsertTrackCommand::collect", 0x277B470, "48 89 5C 24 08 57 48 83 EC 20 49 8B D8 4C 8B C2 48 8B F9 48 85 D2 74 10 48 8B 02 48 8B 51 30 49 8B C8 FF 90 E0 00 00 00 48 85 DB 74 10 48 8B 03 48 8B CB 48 8B 57 28 FF 90 E0 00 00 00 48 8B 5C 24 30 48 83 C4 20 5F C3 CC CC CC CC CC CC CC CC 48 8D 05 ? ? ? ?");
    F("MMoveTrackBeforeOrAfterCommand::collect", 0x2719180, "48 89 6C 24 20 57 48 83 EC 20 48 89 74 24 38");
    F("MMoveCommand::collect", 0x27222A0, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 49 8B D8 48 8B FA 48 8B F1 48 85 D2 74 20 48 8B 02 48 8B 51 38");
    F("MSizeCommand::collect", 0x1EA8580, "48 89 5C 24 08 57 48 83 EC 20 49 8B D8 4C 8B C2 48 8B F9 48 85 D2 74 10 48 8B 02 48 8B 51 58");
    F("MRemoveMultipleCommand::collect", 0x2722310, "48 89 5C 24 08 57 48 83 EC 20 49 8B D8 4C 8B C2 48 8B F9 48 85 D2 74 10 48 8B 02 48 8B 51 50");
    F("MMacroCommand::collect", 0x2718620, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 49 8B F8 48 8B F2 48 83 C1 30");
    // bool (MRenameCommand*): swaps the name of the event and the one in the command, Undo and Redo alike
    F("MRenameCommand::doIt", 0x2720E80, "40 53 56 57 41 56 48 83 EC 48 48 8B F1 45 33 F6");
    // void (VSTVolumeValue*, FString& out), and what it calls: void (double normalized, char16_t out[32], int32 digits, int32 law)
    F("VSTVolumeValue::toText", 0x2BDB0B0, "48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 60");
    F("VSTVolumeValue::textOf", 0x39ED8D0, "48 89 5C 24 08 57 48 83 EC 50 0F 29 74 24 40 41 8B D8");
    F("VstHistoryValueState::getValue", 0x18823E0, "48 8D 41 20 C3 CC CC CC CC CC CC CC CC CC");
    // --- cubays.exp.global: the tempo, signature, marker, chord and arranger tracks. As above: every slot is compared with its function. ---
    // int32 (ITempoObject*, ctx, int 0 jump | 1 ramp from the point before, edit)
    F("MTempoEvent::setType", 0x2777410, "00 CC CC CC CC CC CC CC 48 89 5C 24 08 48 89 6C 24 10 56 57 41 56", 8);
    F("MTempoEvent::getType", 0x15C4900, "8B 41 20 C3 48 83 E9 20 E9 ? ? ? ?");
    // void (ITempoTrack*, bool fixed): no history, nothing when it is so already
    F("MTempoTrackEvent::setFixed", 0x2777570, "48 89 5C 24 08 57 48 83 EC 20 48 8D B9 58 FE FF FF 48 8B D9");
    F("MTempoTrackEvent::isEditLocked", 0x2773EA0, "40 53 48 83 EC 20 48 8B D9 E8 ? ? ? ? 84 C0 74 ? B0 01");
    F("MTimeSignatureEvent::position", 0x276B990, "0F 57 C0 F2 48 0F 2A 41 48 C3");
    F("MRoot::projectMarkerTrack", 0x275DD30, "48 8B 51 78 33 C9 48 85 D2 48 8D 82 A8 01 00 00");
    F("MMarkerEvent::getNumber", 0x1755C20, "8B 41 30 C3 CC CC CC CC CC CC CC CC CC CC CC CC");
    F("MMarkerEvent::setNumber", 0x1BB40C0, "40 53 55 56 57 48 83 EC 38 49 8B F1 41 8B F8 4C 8B D2");
    F("MChordEvent::getStructure", 0x2244C00, "50 00 CC CC 40 53 48 83 EC 20 BA FF", 4);
    F("MChordEvent::getKeyNote", 0x2244C50, "48 8B 41 98 48 83 C1 98 48 FF 60 18");
    F("MChordEvent::getBassNote", 0x2244C60, "48 89 5C 24 08 57 48 83 EC 20 48 8B F9 BA FF FF FF FF");
    F("MChordEvent::getName", 0x2244D20, "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 50 48 8B F2 48 8B D9 48 8D 4C 24 30");
    F("MChordEvent::setStructure", 0x2244EA0, "48 89 5C 24 10 57 48 83 EC 20 0F B7 FA");
    F("MChordEvent::setKeyNote", 0x2244F20, "48 83 EC 28 48 8B 41 98 48 83 C1 98");
    F("MChordEvent::setBassNote", 0x2244F40, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 0F B7 F2 48 8B F9");
    // MChordEvent* (): one reference, with the data of a C major chord; an event made by its class id has none and crashes when it is asked
    F("MChordTrackEditMethods::newChord", 0x1954F90, "40 53 48 83 EC 20 B9 18 01 00 00 E8 ? ? ? ? 48 89 44 24 48");
    // CScoreEventData* (MEvent*, int16 -1): what a chord event keeps its chord in, or null
    F("MEvent::scoreData", 0x1EF8D00, "48 89 5C 24 08 57 48 83 EC 40 0F B7 FA");
    F("MMidiTrackEvent::chordParam", 0x2266840, "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B F9 48 8B 41 10");
    // MPlayRangeEvent* (): one reference
    F("MPlayRangeEvent::create", 0x1C8F460, "C4 20 5F C3 48 89 5C 24 18 57 48 83 EC 20 B9 70", 4);
    F("MPlayOrderList::count", 0x15E46F0, "8B 41 10 C3 CC CC CC CC CC CC CC CC CC CC CC CC");
    F("MPlayOrderList::at", 0x3A8F6F0, "85 D2 78 ? 3B 51 10 7D ? 48 8B 41 18 45 33 C0 48 85 C0 74 ? 44 3B C2 7D ? 48 8B 00 41 FF C0 48 85 C0 75 ? 33 C0");
    // MEventController* (MEvent*): borrowed, null while no window has asked for one
    F("MEvent::controller", 0x27455B0, "37 A7 01 48 8B 5C 24 30 48 83 C4 20 5F C3 CC CC CC CC CC 48 83 EC 28", 19);
    // float, quarter notes per minute: what the Tempo track takes, as its window (0x2E90D50) reads them
    G("gTempoMax", 0x591E030, "F3 0F 2C 05 ? ? ? ? 89 84 24 D0 00 00 00 F3 0F 2C 05 ? ? ? ? 89 84 24 E8 00 00 00", 0, 4, 8);
    G("gTempoMin", 0x591E034, "F3 0F 2C 05 ? ? ? ? 89 84 24 D0 00 00 00 F3 0F 2C 05 ? ? ? ? 89 84 24 E8 00 00 00", 15, 4, 8);
    // cubays.exp.expression: Note Expression, expression maps, articulations
    // double (MMidiNote*): how long it goes on after its end, in the unit of the list it is in
    F("MMidiNote::releaseLength", 0x1A7E010, "F2 0F 10 81 D8 00 00 00 C3");
    F("MMidiNote::sublist", 0x2242D50, "48 8B 81 90 00 00 00 C3 CC");
    // MidiStreamArticulation* (MMidiNote*): what has the Note Expression of a note, borrowed, null: none
    F("MMidiNote::articulation", 0x224AAD0, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B 01 FF 90 30 02 00 00 48 8B D8");
    F("MidiStreamArticulation::sublist", 0x1886040, "48 8B 41 68 C3 CC CC CC CC CC CC CC CC CC CC CC 48 8D 41 68");
    // MMacroCommand* (MMidiNote* that is in a list): gives the note a place for its Note Expression
    F("MMidiNote::makeArticulation", 0x1B7BE00, "48 89 5C 24 10 48 89 6C 24 18 56 57 41 56 48 83 EC 20 48 8B F9 48 8B 01");
    // MMidiEvent* (const SNAParameter*, double position, double value, uint32 channel, above 15: as it is), one reference
    F("NoteExpression::newPoint", 0x224E010, "40 53 55 56 57 48 83 EC 58 0F 29 74 24 40 0F 29 7C 24 30 41 8B E9");
    // double (MMidiEvent*): 0..1
    F("NoteExpression::valueOf", 0x224AF30, "40 53 48 83 EC 20 48 8B D9 48 85 C9 74 2B 48 8B 01 48 8D 15 ? ? ? ?");
    // INoteExpressionInfo* (MMidiTrack*), borrowed, null: the instrument has none
    F("MMidiTrack::noteExpressionInfo", 0x22671C0, "40 53 48 83 EC 20 48 8B 01 FF 90 00 01 00 00 48 8B D8 48 85 C0 74 60");
    // (int16 channel), (int16 channel, int32 index, Steinberg::Vst::NoteExpressionTypeInfo*)
    F("VstMidiInput::expressionCount", 0x2022C80, "40 53 55 56 57 48 83 EC 28 48 8B 59 88");
    F("VstMidiInput::expressionInfo", 0x2022D20, "40 53 55 56 57 41 56 41 57 48 83 EC 38 48 8B 79 88 48 8D B1 70 FF FF FF 49 8B E9 45 8B F0 44 0F B7 FA 48 85 FF 74 7A");
    // Commands, all with memory of Cubase's operator new. MInsertCommand, MRemoveCommand: (memory, MEvent*, MListNode*, 1);
    // the first one takes the reference of the event over.
    F("MInsertCommand::ctor", 0x271B8C0, "48 89 4C 24 08 53 56 57 41 56 48 83 EC 28 41 0F B6 D9 49 8B F0 48 8B FA 4C 8B F1 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 49 89 06 48 8D 05 ? ? ? ? 49 89 46 10 33 C0 66 41 89 46 20 66 41 89 5E 20 48 8D 05 ? ? ? ? 49 89 06 48 8D 05 ? ? ? ? 49 89 46 10 49 89 7E 28 49 89 76 30 49 8B C6 48 83 C4 28 41 5E 5F 5E 5B C3 CC CC CC CC 48 89 4C 24 08 53 48 83 EC 40");
    F("MRemoveCommand::ctor", 0x271C3C0, "48 89 4C 24 08 53 56 57 41 56 48 83 EC 28 41 0F B6 D9 49 8B F0 48 8B FA 4C 8B F1 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 49 89 06 48 8D 05 ? ? ? ? 49 89 46 10 33 C0 66 41 89 46 20 66 41 89 5E 20 48 8D 05 ? ? ? ? 49 89 06 48 8D 05 ? ? ? ? 49 89 46 10 49 89 7E 28 49 89 76 30 49 8B C6 48 83 C4 28 41 5E 5F 5E 5B C3 CC CC CC CC 48 89 4C 24 08 53 56");
    // (memory, MMidiNote*, MListNode*, provider or null); as MSetArticulationNodeCommand: another Note Expression, null: none
    F("MSetNodeCommand::ctor", 0x271CA00, "48 89 4C 24 08 53 56 57 41 56 48 83 EC 28 4D 8B F1");
    // (memory, event, MListNode*, 0, 0, 0, double release length, 0)
    F("MSizeCommand::ctor", 0x271CDD0, "48 89 5C 24 10 48 89 74 24 18 48 89 4C 24 08 57 48 83 EC 30 0F 29 74 24 20 0F 28 F3 49 8B F8 48 8B DA 48 8B F1 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 48 89 06 48 8D 05 ? ? ? ? 48 89 46 10 33 C0 66 89 46 20 48 8D 05 ? ? ? ?");
    F("MCommand::ctor", 0x271B800, "48 89 5C 24 10 48 89 4C 24 08 57 48 83 EC 20 0F B6 DA 48 8B F9 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 48 89 07 48 8D 05 ? ? ? ? 48 89 47 10 33 C0");
    // ExpressionMapPool* (MRoot*), made when there is none
    F("ExpressionMapPool::of", 0x1B29D70, "48 89 5C 24 10 57 48 83 EC 30 48 85 C9 75 0D 33 C0 48 8B 5C 24 48 48 83 C4 30 5F C3 48 8D 79 28");
    // ExpressionMap* (pool, ExpressionMap*, bool by the name too): the same map, borrowed, null: not there
    F("ExpressionMapPool::same", 0x1B29B40, "40 53 55 56 57 41 56 41 57 48 83 EC 28 45 0F B6 F8 48 8B EA 48 85 D2");
    // ExpressionMap* (FNPath*), one reference; null when the file cannot be opened, without slots when it is no map
    F("ExpressionMap::fromFile", 0x1B68450, "48 89 5C 24 18 48 89 74 24 20 57 48 81 EC A0 00 00 00 48 8B D1");
    F("MMidiTrack::expressionMap", 0x2266CE0, "48 8B 81 A8 04 00 00 48 85 C0");
    F("MMidiTrack::setExpressionMap", 0x2275380, "40 53 55 56 57 48 83 EC 38 48 8B FA 48 8B D9 48 83 3D ? ? ? ? 00");
    // bool (USlotVisuals*, attribute, bool of a note, 1): the attribute is this articulation
    F("USlotVisuals::matches", 0x1B26F70, "40 53 55 56 57 48 83 EC 58 41 0F B6 E9");
    // attribute* (USlotVisuals*), one reference
    F("USlotVisuals::newAttribute", 0x1B528A0, "40 53 55 56 57 41 56 48 81 EC A0 00 00 00 48 8B E9");
    // attribute* (attribute list, uint32 id, null), borrowed
    F("AttributeList::find", 0x166E020, "40 57 48 83 EC 20 49 8B F8 E8 ? ? ? ? 48 85 C0 75 06 48 83 C4 20 5F C3 0F B7 48 18 48 89 5C 24 30 F6 C1 02 74 06 48 8B 58 10 EB 6B 33 DB 66 0F BA E1 08 73 62 48 8B 48 10 48 89 5C 24 48 48 85 C9 74 36 48 8B 01 4C 8D 44 24 48 48 8D 15 ? ? ? ? FF 10 48 8B 5C 24 48 48 85 DB 74 37 48 8B 03 48 8B CB FF 50 10 85 C0 75 09 33 DB 48 89 5C 24 48 EB 05 48 8B 5C 24 48 48 85 DB 74 17 48 8B 03 48 8D 15 ? ? ? ? 41 B0 01 48 8B CB FF 50 38 84 C0 75 02 33 DB 48 85 FF 74 2A 48 85 DB 74 25 48 8B 03 41 B0 01 48 8B D7 48 8B CB FF 50 38 33 C9 84 C0 48 0F 45 CB 48 8B 5C 24 30 48 8B C1 48 83 C4 20 5F C3 48 8B C3 48 8B 5C 24 30 48 83 C4 20 5F C3 CC CC CC CC CC CC CC CC CC CC CC F2 0F 10 41 70");
    F("CmArray::count", 0x15EBD80, "8B 41 1C C3");
    // cubays.exp.meters: void (channel, uint8 hold, int32 ms); float (FloatValue*)
    F("VSTChannel::updateMeters", 0x2C45D30, "48 8B C4 53 55 56 57 41 54 41 55 41 56 41 57 48 81 EC B8 02 00 00 0F 29 70 A8");
    F("FloatValue::get", 0x3AB3A50, "F3 0F 10 41 50 C3 CC CC CC CC CC CC CC CC CC CC F3 0F 10 41 14 0F 57 C9");
    F("CmArray::at", 0x1653D60, "85 D2 78 11 3B 51 1C 7D 0C 48 8B 41 20 48 63 D2 48 8B 04 D0");
    // Scores commands: (memory, event, MListNode*, attribute), the last one (.., the old one, the new one)
    F("Scores::MAddData::ctor", 0x1EF6180, "48 89 4C 24 08 53 56 57 41 56 48 83 EC 28 49 8B F1 49 8B F8 48 8B DA 4C 8B F1 B2 01 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 49 89 06 48 8D 05 ? ? ? ? 49 89 46 10 49 89 5E 28 49 89 7E 30 49 89 76 38 48 8B 03 48 8B CB FF 50 08 48 8B 07 48 8B CF FF 50 08 48 8B 06 48 8B CE FF 50 08 90 49 8B C6");
    F("Scores::MRemoveData::ctor", 0x1EF6340, "48 89 4C 24 08 53 56 57 41 56 48 83 EC 28 49 8B F1 49 8B F8 48 8B DA 4C 8B F1 B2 01 E8 ? ? ? ? 90 48 8D 05 ? ? ? ? 49 89 06 48 8D 05 ? ? ? ? 49 89 46 10 49 89 5E 28 49 89 7E 30 49 89 76 38 48 8B 03 48 8B CB FF 50 08 48 8B 07 48 8B CF FF 50 08 48 8B 06 48 8B CE FF 50 08 90 48 8D 05 ? ? ? ?");
    F("Scores::MReplaceData::ctor", 0x1EF6550, "48 89 4C 24 08 53 56 57 41 56 48 83 EC 28 49 8B F9 49 8B F0 4C 8B F2");
    // MScoreEvent* (memory, uint8 sort: 3 text, 0x18 symbol)
    F("MScoreEvent::ctor", 0x1F17060, "48 89 5C 24 10 48 89 4C 24 08 57 48 83 EC 20 0F B7 DA");
    F("MScoreEvent::setPosition", 0x1F19690, "F2 0F 11 89 98 00 00 00");
    F("MScoreEvent::position", 0x1F18370, "F2 0F 10 81 98 00 00 00 C3");
    // void (MEvent*, attribute, int16 -1: behind the others)
    F("MEvent::addScoreData", 0x1EF8570, "48 85 D2 0F 84 ? ? ? ? 53 55 56 57 48 83 EC 38 41 0F BF F0");
    // ScTextAttrib* (memory, int16 group): the text that ends a group of articulations
    F("ScTextAttrib::ctorEndOfGroup", 0x1F05690, "48 89 5C 24 10 48 89 4C 24 08 57 48 83 EC 30 0F B7 DA 48 8B F9 C7 44 24 20 00 00 00 00 E8 ? ? ? ? C7 44 24 20 01 00 00 00 66 89 9F 98 00 00 00");
    // int16* (unused, int16*, MScoreEvent*): the group it ends, -1: none
    F("ExpressionMap::endOfGroup", 0x1AFEA50, "40 53 48 81 EC E0 00 00 00 48 8B DA 48 8D 54 24 20");
    // --- cubays.exp.plugins, cubays.exp.chain: the channel strip, the EQ and the Pre section of a channel ---
    // Binding::Value* (IController*, const char* name): "eqs:band1:on" and "inputFilter:active" of a channel, "band1:on" of its
    // EQ, "lowCutFreq" of its Pre section
    F("VSTChannel::lookupValue", 0x2C3AA30, "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 E1 48 81 EC 98 00 00 00 48 8B FA 48 8B F1");
    F("VstCtrlEQ::lookupValue", 0x2B8F400, "48 89 5C 24 20 56 48 83 EC 20 48 8B DA 48 8B F1 48 85 D2 75 0D");
    F("VstCtrlInputFilter::lookupValue", 0x2B97760, "40 53 55 56 57 48 83 EC 68 48 8B F2 48 8B E9 48 85 D2 75 0B");
    // int (APluginSlot*): what goes into the slot, one of the SlotKind numbers. Caller: 0x1635F00 (a pick in the slot's menu)
    F("APluginSlot::slotKind", 0x162FE10, "40 53 48 83 EC 20 83 B9 84 02 00 00 02 48 8B D9 75 3B");
    // bool (const FUID*, int slotKind): the plug-in is installed, switched on, and its sub-categories name this kind. The test of the
    // slot's menu (0x1635F00); setFx has none
    F("PluginKind::fits", 0x1CB3880, "40 55 53 56 57 48 8B EC 48 83 EC 68 48 63 FA 48 8B D1");
    // The registry of components, which has the modules of the channel strip; the Plug-in Manager leaves them out (0x1CB3F40).
    // PluginComponent* (registry, const char* type, uint32 position), null from the end on. Caller: 0x1CC3150 (the Plug-in Manager's lists)
    F("ComponentRegistry::at", 0x3AACC30, "40 53 55 56 57 48 83 EC 48 41 8B E8 48 8B F1");
    // PluginComponent* (registry, const FUID*, const char* type or null)
    F("ComponentRegistry::find", 0x3AAC870, "40 53 55 56 57 48 83 EC 48 49 8B C0");
    F("VstOpBus::number", 0x1919880, "8B 81 28 02 00 00 C3 CC");
    G("gComponentRegistry", 0x59AA758, "40 55 53 56 57 48 8B EC 48 83 EC 68 48 63 FA 48 8B D1 48 8B 0D ? ? ? ?", 18, 3, 7);

    // --- cubays.exp.pattern: what is in the patterns of a track (Pattern Editor); more of it above, with Currentern's ---
    F("MMidiTrackEvent::patternSequencer", 0x2267870, "48 8B 81 E0 01 00 00 C3");           // null: no patterns yet
    F("MPatternEvent::patternNr", 0x16B7DB0, "8B 41 60 C3 CC CC CC CC CC CC CC CC CC CC CC CC");
    F("PatternEditorModel::getLanePitch", 0x34F1910, "48 83 EC 28 83 79 04 00 4D 63 D0");     // (model, pattern, lane)
    F("PatternEditorModel::isLaneSilent", 0x34F21C0, "83 79 04 00 75 49");                    // muted, or not solo while another is
    F("PatternEditorModel::getLaneMeta", 0x34F1520, "48 63 C2 48 C1 E0 07 48 03 41 28");      // a lane in all patterns of a drum track
    F("PatternEditorModel::getAutoMeta", 0x34F1510, "48 63 C2 48 8D 04 80 48 C1 E0 04 48 03 41 40");
    F("PatternEditorModel::getCCMeta", 0x34F1670, "48 63 C2 48 8D 04 40 48 C1 E0 04 48 03 41 58");
    F("Pattern::getLaneStepDuration", 0x34F7E60, "40 57 48 83 EC 20 48 63 C2");               // ticks, 480 to the quarter
    F("Pattern::getAutoLaneCount", 0x168C940, "48 8B 41 28 48 2B 41 20 48 C1 F8 05 C3");
    F("Pattern::getAutoLane", 0x34F6CF0, "48 63 C2 48 C1 E0 05 48 03 41 20");
    F("Pattern::getCCLaneCount", 0x34F76A0, "48 8B 41 40 48 2B 41 38 48 C1 F8 05");
    F("Pattern::getCCLane", 0x34F74A0, "48 63 C2 48 C1 E0 05 48 03 41 38 C3 CC");
    F("Pattern::velDoubleToInt", 0x3976890,                                                   // int (const double*)
      "F2 0F 10 01 F2 0F 10 0D ? ? ? ? 66 0F 2F C8 72 0D F2 0F 59 05 ? ? ? ? F2 0F 2C C0 C3 F2 0F 5C C1 F2 0F 59 05 ? ? ? ?");
    F("MMidiTrack::drumMap", 0x2266BB0, "48 8B 81 68 04 00 00 48 85 C0 74 08");               // PDrumMap*, null: none
    F("PDrumMap::entryOf", 0x2318D00, "48 89 5C 24 08 57 48 83 EC 20 48 8B 41 28 48 8D 59 28 4C 8B C9");   // (map, pitch, 0)
    // IVstDrumMachine* (MMidiTrackEvent*), null: the track plays another instrument
    C("IVstDrumMachine::of", 0x1AEDE90, "48 8B CB E8 ? ? ? ? 48 85 C0 75 4F 33 DB 48 8B CF", 3);
    // The sounds of "GM Map", which stand in where a track has no drum map: { int16 pitch, const char16_t* name, .. }
    G("gGmDrums", 0x5514360, "48 8D 1D ? ? ? ? F2 0F 10 35 ? ? ? ? B9 B8 00 00 00 E8", 0, 3, 7);

    // --- cubays.exp.modifiers: the MIDI Modifiers of a track ---
    // PMidiChannel* (MMidiTrack*); an instrument track's: that of its channel, null while the track is disabled
    F("MMidiTrack::midiChannel", 0x1C80610, "48 8B 81 C8 00 00 00 C3");
    F("MInstrumentTrack::midiChannel", 0x1AE6E30, "48 8B 81 C8 00 00 00 48 85 C0 75 01");
    // TrackParaEffect* (PMidiChannel*): the first insert slot, null when something else is in it
    F("PMidiChannel::trackPara", 0x23359A0, "40 53 48 83 EC 20 48 8B D9 48 8B 89 B8 2B 00 00 48 85 C9");
    // Binding::Value* (IController*, const char* name): "tparamsBypass" .. of a channel; "transpose", "random1Target" .. of the modifiers
    F("PMidiChannel::lookupValue", 0x2338D00,
      "48 89 5C 24 08 55 56 57 41 56 41 57 48 8D 6C 24 C0 48 81 EC 40 01 00 00 0F 29 B4 24 30 01 00 00 48 8B DA");
    F("VstInstrumentMidiChannel::lookupValue", 0x1AF2920, "48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B F9 48 85 D2 74 20");
    F("TrackParaEffect::lookupValue", 0x2205060,
      "48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B F9 48 8D 15 ? ? ? ? 48 8B CB E8 ? ? ? ? 85 C0 75 1D 48 8D 4F C0 48 8B 01 BA 10 27 00 00");
    F("FloatValue::editFloat", 0x3AB4470, "40 53 48 83 EC 20 48 8B 01 48 8B D9 FF 90 38 02 00 00 48 8B 03");       // void (float): and tells its owner

    // --- object layout (16.0.10) ---
    m.offsets = {
        { "MProject.activeRoot",          0xF8 },
        // Edit History for mods (undo.cpp): MRoot -> its GUndoManager, and what the core API reads and calls there
        { "MRoot.impl",                          0x180 },  // 0x178 in 16.0.5 (MRoot grew 8 bytes at +0xC8)
        { "MRootImpl.undoManager",               0xC0 },   // IUndoManager* (= GUndoManager + 0x10)
        { "GUndoManager.iundoManager",           0x10 },
        { "GUndoManager.batch",                  0x88 },
        { "GUndoManager.currentNode",            0xA0 },   // GActionNode*: what Undo takes next; the one without an action: nothing
        { "GActionNode.action",                  0x08 },   // GAction*
        { "GActionNode.parent",                  0x10 },   // the row below
        { "GActionNode.activeChild",             0x18 },   // what Redo takes after it
        { "GAction.secondOfDay",                 0xB0 },   // int32, of its CmTime at +0x98: local time + _timezone, may be negative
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
        { "IUndoManager.vslot.batch",            23 },     // -> GUndoManager + 0x88
        { "IUndoBatch.vslot.run",                1 },      // void (bool): on before the first undo, off after the last; its listeners are told once
        { "IUndoGrouping.vslot.beginGroup",      1 },
        { "IUndoGrouping.vslot.endGroup",        2 },      // bool (const char16_t* title): 1 only when it added a step
        { "MRoot.trackList",              0x90 },
        { "MRoot.projectIface",           0x98 },    // IProject4 subobject inside MRoot
        { "MRoot.vslot.getName",          55 },      // +0x1B8: const char16_t* getName(), the name in the window title (borrowed)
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
        { "ModService.vslot.setRootValue", 43 },       // void (IParamIfc*, const DeviceParamID*, double, bool held): the setting; held: he has the control, the modulator lets it be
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
        { "UDesktop.focusView",           0x80 },    // UView* that has the focus among Cubase's own views; null: none
        { "UDesktop.vslot.isModal",       117 },   // a modal dialog is open, also Windows' own ones that Cubase opens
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
        { "UWindow.flag.closeOnDeactivate",      12 },     // bit of the flags: a drop-down list or popup (setCloseOnDeactivate)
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
        // cubays.exp.mixer: channel values
        { "IValue.vslot.setNormalized",                29 },     // +0xE8: void setNormalized(float, bool notify)
        { "VSTVolumeValue.vslot.getGain",              77 },     // +0x268: float, linear
        { "VSTVolumeValue.vslot.setGain",              78 },     // +0x270: void setGain(float linear)
        { "VSTVolumeValue.math",                       0x70 },   // IValueTransformer: the fader law
        { "VSTVolumeMath.vslot.dbToPosition",          3 },      // float (float dB) -> 0..1
        { "VSTVolumeMath.vslot.positionToDb",          4 },      // float (float 0..1) -> dB, -255 at 0
        { "VSTPanner.type.oneHandle",                  2 },      // "panner:pannerType": Stereo Balance; 0 / 1 (Dual, Combined) have two handles, 5 / 10 are surround
        { "VSTPanner.type.monoToStereo",               4 },      // by the widths of channel and bus (0x2BA4240): one handle too
        { "VSTPanner.type.stereoToMono",               8 },      // one handle; 6 (mono to mono), 7 and 9 have none
        // cubays.exp.mixer: solo
        { "PMixerChannel.soloHandler",                 0x250 },  // PSoloHandler sub-object
        { "PSoloHandler.vslot.isSoloed",               2 },
        { "PSoloHandler.vslot.isDefeated",             3 },
        { "PSoloHandler.flags",                        0x28 },   // 1 soloed, 2 muted, 4 own mute, 8 solo defeat
        { "PSoloHandler.flag.ownMute",                 4 },      // set by the mute update when a solo starts (0x29FC1F0): was muted before
        { "PSoloHandler.sources",                      0x20 },   // TLinkedList<PSoloHandler*>*: the channels routed into this one; null: none
        { "PSoloManager.channels",                     0x20 },   // TLinkedList<PSoloHandler*>: every channel a solo can mute (no VCA fader)
        { "PSoloManager.exempt",                       0x48 },   // TLinkedList<PSoloHandler*>: not muted by this solo (signal path)
        { "PSoloManager.soloCount",                    0xC8 },   // int32: soloed channels
        { "TLinkedList.vslot.contains",                12 },     // bool (const T*)
        // cubays.exp.mixer: automation
        { "MTrackEvent.automationNode",                0x60 },   // MAutomationNode*
        { "MAutomationNode.iautomation",               0x110 },  // IAutomation sub-object
        { "IAutomation.vslot.lane",                    4 },      // IAutomationTrack* (int 0 volume | 1 pan | 2 mute .., bool create)
        { "MAutomationTrackEvent.laneIface",           0x1A8 },  // IAutomationTrack sub-object
        { "MListNode.vslot.count",                     27 },     // +0xD8: int32: its events; of a lane, its points
        // cubays.exp.mixer: linked channels
        { "MixerValueSynchronizer.mode",               0x28 },   // int32, see MixerValueSynchronizer::setMode
        { "MixerValueSynchronizer.mode.qLink",         2 },
        { "MixerValueSynchronizer.held",               0x30 },   // TArray<OPtr<PLinkValueSet>>: a linked control being held, with its linked values
        { "PMixerChannel.vslot.getGroup",              115 },    // +0x398: PMixerGroup* of its Link Group, or null
        { "PMixerChannel.tag.selected",                4000 },   // getValueByTag: selected in the MixConsole
        { "PMixerGroup.members",                       0x58 },   // TArray<PMixerChannel*>
        { "VSTVCAChannel.controlledGroup",             0x1700 }, // PMixerGroup* the VCA fader controls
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
        // --- cubays.exp.arrange: Cubase's own project interfaces (host context -> IHostClasses; MRoot + projectIface = IProject) ---
        { "IHostClasses.vslot.createInstance",         3 },      // bool (const GUID* cid, void** out): 0 = made, one reference
        { "IProject.vslot.getLength",                  3 },      // double: the project's length in seconds
        { "IProject.vslot.getTempoTrack",              13 },     // ITempoTrack*, borrowed
        { "IProject.vslot.getSignatureTrack",          14 },     // ISignatureTrack*, borrowed
        { "IProject.vslot.editContext",                16 },     // (IProjectObject* or null for the track list): one reference; null when it is not in the project
        { "MEditContext.iface",                        0xE0 },   // what editContext answers -> the MEditContext it is in
        { "MEditContext.vslot.getProject",             25 },     // MRoot*, borrowed
        { "MContext.list",                             0x30 },   // MListNode*, borrowed: where the edit puts what it adds
        { "IProject.vslot.createTrack",                17 },     // (const char* type): one reference; null for an unknown type
        { "MEvent.projectObject",                      0x20 },   // MEvent -> its IProjectObject sub-object
        { "IProjectObject.vslot.getName",              10 },     // const char16_t*
        { "IProjectObject.vslot.setName",              11 },     // int32 (ctx, const char16_t*, edit)
        { "IProjectObject.vslot.setMuted",             15 },     // int32 (ctx, bool, edit)
        { "IProjectObject.vslot.getStart",             20 },     // double (ctx): seconds
        { "IProjectObject.vslot.setStart",             21 },     // int32 (ctx, double seconds, edit): a move, the length stays
        { "IProjectObject.vslot.getEnd",               24 },
        { "IProjectObject.vslot.setEnd",               25 },
        { "IProjectObject.vslot.getChildren",          28 },     // IProjectIterator*, one reference
        { "IProjectObject.vslot.getParent",            29 },     // the object whose list holds it, borrowed
        { "IProjectIterator.vslot.next",               3 },      // IProjectObject*, borrowed; null at the end
        { "IProjectIterator.vslot.first",              5 },
        { "IProjectEdit.vslot.commit",                 4 },      // void (IProject*, const char16_t* title)
        { "IProjectEdit.vslot.insert",                 5 },      // int32 (ctx, object): takes the caller's reference when it answers 0
        { "IProjectEdit.vslot.remove",                 6 },      // int32 (ctx, object)
        { "IMidiPart.vslot.initContent",               7 },      // int32 (null, the track whose time format the content takes)
        { "IMidiEvent.vslot.getChannel",               4 },
        { "IMidiEvent.vslot.setChannel",               5 },      // int32 (ctx, int32, edit)
        { "IMidiEvent.vslot.getPitch",                 6 },
        { "IMidiEvent.vslot.setPitch",                 7 },
        { "IMidiEvent.vslot.getVelocity",              8 },
        { "IMidiEvent.vslot.setVelocity",              9 },
        { "MMidiEvent.values",                         0x78 },   // MMidiEvent -> its value interface; the two functions below take it
        { "MidiEventValues.vslot.get",                 1 },
        { "MidiEventValues.vslot.set",                 2 },
        { "MidiEventValues.kind.controller",           2 },
        { "MidiEventValues.kind.polyPressure",         3 },
        { "MidiEventValues.kind.afterTouch",           4 },
        { "MidiEventValues.kind.pitchBend",            5 },
        { "ITempoTrack.vslot.getTempoAt",              3 },      // float (double ppq): quarter notes per minute
        { "ITempoTrack.vslot.secondsToPpq",            5 },      // double (double)
        { "ITempoTrack.vslot.ppqToSeconds",            6 },      // double (double)
        { "ITempoTrack.vslot.isFixed",                 10 },
        { "ISignatureTrack.vslot.positionAt",          8 },      // void (double ppq, Position* out)
        { "ISignatureTrack.vslot.barToPpq",            9 },      // double (int64 bar from 0, int32 beat from 0, double ticks)
        { "MEvent.vslot.isSelected",                   40 },
        { "MEvent.vslot.isMuted",                      43 },
        { "MEvent.vslot.getPriority",                  49 },     // int32
        { "MEvent.vslot.setPriority",                  50 },
        { "MMidiPartEvent.vslot.clone",                25 },
        { "MEvent.vslot.isEditLocked",                 60 },     // any of the three lock attributes; a track: also frozen
        { "MTrackEvent.vslot.mayRemove",               133 },    // bool (int32 0): not for a frozen or fixed track (Stereo Out ..)
        { "PTrackCreator.sortIn",                      0x28 },   // uint8 in the ITrackCreator part: afterEdit has something to do
        { "MDeviceTrackEvent.kind",                    0x1B0 },  // int32
        { "MDeviceTrackEvent.audio",                   0x1A8 },  // IAudioTrack
        { "PProjectEdit.iface",                        0x10 },   // IProjectEdit
        { "FolderGroupService.vslot.folderOfChannel",  3 },      // (MTrackEvent*): not null when the track is the group channel of the folder it is in
        { "FolderGroupService.vslot.isFolderMidi",     12 },     // bool (MTrackEvent*): the MIDI track a folder keeps for itself
        { "MTrackEvent.flags",                         0x78 },   // uint32
        { "MTrackEvent.flag.expanded",                 0x200 },  // a folder: open
        { "MFolderTrack.folder",                       0x1D8 },  // IFolderTrack
        { "IFolderTrack.vslot.groupTrack",             9 },      // MTrackEvent*: the group channel's track, null: it has none
        { "IFolderTrack.vslot.midiTrack",              10 },     // MMidiTrackEvent*: only an instrument stack has one
        { "IFolderTrack.vslot.takes",                  12 },     // bool (MTrackEvent*): a stack takes instrument tracks and the like, up to ten; null: is there room
        { "MTrackEvent.vslot.mayGo",                   121 },    // bool (MTrackList*, MTrackEvent* the folder or a track in it, or null): asked at a drag
        { "PArrangement.setup",                        0x110 },  // PArrangeSetup* (Project Setup)
        { "PArrangeSetup.barOffset",                   0xA8 },   // int32: Bar Offset of Project Setup
        { "IUndoManager.vslot.getTopRedo",             8 },      // GAction*: what Redo takes next
        { "IUndoManager.vslot.isBlocked",              14 },     // an undo or redo runs, or a group is open
        { "TGTransport.vslot.isPlaying",               23 },
        // --- cubays.exp.chain: plug-ins, slots, sends and outputs ---
        // size_t: the calls being tracked. Above 0 while any slot's setFx runs, whoever called it, and from a MixConsole Undo or
        // Redo until it is applied at the next Idle (0x2CF9DE0, 0x2CF9D50 push; 0x2CF9A40, 0x2CF8340 pop)
        { "Tracker.callDepth",                         0xE8 },
        { "Tracker.queueBegin",                        0x68 },   // calls the next Idle makes before it looks at the pending slot change (0x2CFCF3F)
        { "Tracker.queueEnd",                          0x70 },
        { "PluginManager.vslot.count",                 4 },      // int32 (int kind): 0 effects, 1 instruments
        { "PluginManager.vslot.find",                  8 },      // PluginInformation* (int kind, const FUID*), or null
        { "PluginManager.vslot.at",                    9 },      // PluginInformation* (int kind, uint32 index)
        { "PluginInformation.vslot.name",              1 },      // const char16_t*
        { "PluginInformation.vslot.vendor",            2 },      // const char16_t*
        { "PluginInformation.vslot.subCategories",     3 },      // FString*: "Fx|Dynamics"
        { "PluginInformation.vslot.classId",           5 },      // const FUID*
        { "PluginInformation.vslot.isActive",          6 },      // not switched off in the Plug-in Manager
        { "PluginInformation.vslot.useCount",          7 },      // int32: how many are loaded
        { "PluginInformation.vslot.atLimit",           17 },     // it can be loaded once only, and is
        { "PluginInformation.component",               0x08 },   // the entry in the list of installed plug-ins
        { "PluginComponent.iface",                     0x10 },
        { "PluginComponent.vslot.limit",               3 },      // int32 (), on the interface: how many this Cubase allows, 0x7FFFFFFF: any number
        { "FUID.bytes",                                0x08 },   // the class id in COM byte order, after the vtable
        { "APluginSlot.vslot.setFx",                   138 },    // +0x450
        { "SetFxParams.activate",                      0x18 },   // after the FUID at 0. Switches the slot on when it is off
        { "SetFxParams.openEditor",                    0x19 },
        { "SetFxParams.dontAsk",                       0x1A },   // 0: may ask before it takes a plug-in out
        { "SetFxParams.defaultPreset",                 0x1B },
        { "SetFxParams.outArrangement",                0x28 },   // the last field, a pointer like the one before it; null in every caller read
        { "APluginSlot.flags",                         0x258 },
        { "APluginSlot.flag.missing",                  0x20 },   // the project's plug-in is not installed
        { "APluginSlot.flag.deactivated",              0x40 },
        { "APluginSlot.flag.constrained",              0x80 },   // taken out of the signal by Constrain Delay Compensation
        { "APluginSlot.flag.unloaded",                 0x100 },  // deactivated and its component is gone (also a freeze)
        { "APluginSlot.vslot.getOperator",             118 },    // +0x3B0: its VstOpEffect*, null for an empty slot
        { "APluginSlot.patcher",                       0x268 },  // VstOpPatcher*
        { "APluginSlot.wantedInputs",                  0x298 },  // the arrangements asked for, empty: as the plug-in and the channel have it
        { "APluginSlot.wantedOutputs",                 0x2F0 },
        { "VstOperator.vslot.inputArrangement",        29 },
        { "VstOperator.vslot.outputArrangement",       30 },
        { "VstOpPatcher.vslot.inputWires",             46 },
        { "VstOpPatcher.vslot.outputWires",            47 },
        { "VstOpPatcher.vslot.pluginOp",               49 },
        { "VstOpPatcher.vslot.sourceOp",               53 },
        { "WireNode.wire",                             0x10 },   // a std::list node: next and prev, then the value
        { "WireNode.speaker",                          0x1C },   // int32: of the other end
        { "Effect.tag.sideChain",                      0x100B }, // Binding::Value: the side-chain switch in the plug-in's window
        { "VstOpEffect.vslot.sideChainCount",          35 },
        { "VstOpEffect.vslot.sideChainAt",             36 },     // VstOpBus* (int)
        { "VSTBusValue.vslot.fillMenu",                70 },     // +0x230: makes the menu of destinations anew
        { "VSTBusValue.menu",                          0x58 },   // UMenu*
        { "VSTBusValue.buses",                         0x70 },   // VSTBusCollection*
        { "VstOpBus.name",                             0x18 },   // std::u16string
        { "VstOpBus.parent",                           0x40 },   // the VstOpBus a child bus belongs to; its name goes behind the child's
        { "VstOpBus.vslot.type",                       42 },     // int32, see the four below
        { "VstOpBus.type.group",                       0x0E },
        { "VstOpBus.type.output",                      0x12 },
        { "VstOpBus.type.fx",                          0x11 },
        { "VstOpBus.type.sideChain",                   0x13 },
        { "VSTChannel.inputBus",                       0x15A8 }, // VstOpBus*: what a send or an output to this channel goes into
        { "UMenu.vslot.itemAt",                        9 },      // on menu + 0xD0: UMenuItem + UMenuItem.iface
        { "UMenuItem.iface",                           0x10 },
        { "UMenuItem.vslot.getTag",                    9 },      // on the sub-object above; a destination: its bus number, 0 "No Bus"
        { "UMenuItem.vslot.getSubMenu",                27 },     // UMenu*, or null
        { "UMenuItem.flags",                           0x50 },
        { "UMenuItem.flag.enabled",                    1 },
        { "UMenuItem.flag.separator",                  0x200 },
        { "MListNode.vslot.at",                        28 },     // +0xE0: MEvent* (int), borrowed
        { "TGTransport.vslot.isRecording",             31 },
        { "MPartEvent.vslot.getContent",               70 },     // MMidiPart*, borrowed
        { "FMemoryStream.objectSize",                  0x100 },
        { "FMemoryStream.data",                        0xC8 },
        { "FMemoryStream.size",                        0xD8 },   // int64: the bytes written
        // --- cubays.exp.chain: the order of the inserts, and where a MIDI track plays ---
        { "ASlotFolder.position",                      0x268 },  // the interface below
        { "SlotPosition.vslot.preFader",               4 },      // int32 (): how many slots come before the fader
        { "ValueProxy.vslot.target",                   72 },     // Binding::Value*
        { "PPortValue.vslot.rebuildMenu",              70 },     // makes the menu of ports anew
        { "PPortValue.menu",                           0x58 },   // UMenu*; the tag of an item: the port's id, 0 "Not Connected"
        { "PPort.vslot.name",                          35 },
        { "PMidiChannel.tag.channel",                  0xFA6 },  // -1 "Any", 0 .. 15
        { "PMidiChannel.tag.output",                   0xFA8 },  // a ValueProxy of a PPortValue; the port's id
        { "MouseTool.iface",                           0x10 },
        { "MouseTool.vslot.modifierMode",              19 },     // int32 ()
        // --- cubays.exp.view: selecting and showing in the project window ---
        { "IProjectObject.vslot.isSelected",           12 },     // bool ()
        { "IProjectObject.vslot.select",               13 },     // int32 (ctx or null, bool on): this one only
        { "IProject.vslot.getWindow",                  15 },     // FUnknown* of the UWindow, borrowed
        { "UWindow.controller",                        0x48 },   // FUnknown* of a project window's MTimeEditController
        { "CmLinkedList.head",                         0x18 },   // first and last node
        { "MTrackEvent.vslot.rows",                    75 },     // the list the event is in, or null
        { "MTrackList.flags",                          0x50 },
        { "MTrackList.flag.oneTrack",                  0x100 },  // all in it are rows of one track, and the first is armed for all
        { "ProjectControllerAccessor.vslot.controllerOf", 3 },   // FUnknown* (project), borrowed
        { "TrackScroll.vslot.scrollToTrack",           4 },      // int32 (MTrackEvent*): 0 done, else the Track List does not have it
        { "PTimeEditController.vslot.zoomToRange",     45 },
        { "PTimeEditController.vslot.visibleRange",    51 },     // bool (TTime* start, TTime* end)
        { "TTime.value",                               0x10 },   // double
        { "PTimeEditController.converter",             0x380 },  // between a time and a pixel, at the present zoom
        { "PTimeEditController.scroller",              0x440 },  // of the time axis
        { "PTimeEditController.vslot.updateViews",     56 },     // void (bool the other views too), after a change of what is shown
        { "TimeScroller.value",                        0x8 },    // its UScrollValue
        { "UScrollValue.control",                      0x10 },   // the sub-object the scroll bar sets it through
        { "UScrollValue.vslot.change",                 6 },      // void (int32 pixel): set, and whoever follows it is told
        { "ProjectZones.vslot.show",                   17 },
        { "ProjectZones.vslot.isShown",                19 },
        { "UDesktop.frontWindow",                      0xD8 },   // UWindow*: where a command goes; null: none
        { "UDesktop.windows",                          0xE0 },   // CmLinkedList of UWindow*
        { "GEditController.units",                     0x280 },  // CmLinkedList of GEditUnitController*
        { "GEditUnitController.views",                 0x38 },   // CmLinkedList of UView*
        { "GViewer.selectionModel",                    0x70 },   // null until something asks for it
        { "GSelectionModel.current",                   0x10 },   // a PEventSelection or a PRangeSelection, by the tool
        { "PRangeSelection.state",                     0x10 },   // int32: 0 nothing, 1 clicked, 2 drawn
        { "PTrackViewList.rows",                       0x388 },  // PTrackList*
        { "PTrackList.entries",                        0x10 },   // CmArray
        { "CmArray.vslot.at",                          33 },     // item (int32)
        { "PTrackListEntry.event",                     0x50 },   // MTrackEvent*
        { "PMidiViewer.editContext",                   0x138 },  // MEditContexts: the parts it shows, and which of them an edit changes
        { "MEditContexts.list",                        0x8 },    // CmLinkedList of MEditContext*, the active one first
        { "MEditContexts.scope",                       0x30 },   // int32, read by 0x2DA2E00: 0 all of them, 1 the active one, 2 the ones on its track
        { "MEditContext.track",                        0x38 },   // handed on from the context of the track
        { "MEditContext.vslot.part",                   27 },     // MMidiPartEvent*
        { "MTrackVariation.name",                      0x10 },   // FString
        { "MTrackVariation.id",                        0x38 },   // int32
        { "MSwapNodesCommand.size",                    0x38 },
        { "MRemoveTrackVariationCommand.size",         0x40 },
        { "MRenameTrackVariationCommand.track",        0x28 },   // MTrackEvent*, not counted
        { "MRenameTrackVariationCommand.index",        0x30 },   // int32
        { "MRenameTrackVariationCommand.name",         0x38 },   // FString: the new name, once done the old one
        // --- cubays.exp.song: the transport Cubase offers its project plug-in (host class {7E64890C-..}), tempo and signature
        // events, requests. Times are seconds. ---
        { "ITransport.vslot.start",                    3 },      // bool (): false also when it begins, a moment later
        { "ITransport.vslot.stop",                     4 },
        { "ITransport.vslot.isPlaying",                5 },
        { "ITransport.vslot.setPosition",              9 },      // void (double): a locate
        { "ITransport.vslot.getCursor",                10 },     // double: slot 8 has only where the last locate went
        { "ITransport.vslot.setLocators",              12 },     // void (double left, double right)
        { "ITransport.vslot.getLeftLocator",           13 },
        { "ITransport.vslot.getRightLocator",          14 },
        { "ITransport.vslot.setCycle",                 15 },     // void (bool)
        { "ITransport.vslot.isCycle",                  16 },
        { "MTempoTrackEvent.vslot.setFixedTempo",      156 },    // bool (double bpm): one step of the Edit History, as from the transport
        { "ITempoTrack.vslot.getFixedTempo",           8 },      // float
        { "ITempoObject.vslot.getBpm",                 3 },      // float
        { "ITempoObject.vslot.setBpm",                 4 },      // int32 (ctx, float, edit)
        { "ISignatureObject.vslot.getNumerator",       3 },      // int16
        { "ISignatureObject.vslot.getDenominator",     4 },
        { "ISignatureObject.vslot.setSignature",       5 },      // int32 (ctx, int num, int den, edit)
        { "IProjectPluginHost.vslot.request",          3 },      // int32 (const char* const* json, callback, uint64* id): the callback gets one more reference, id is always written
        { "FNPath.size",                               0xE8 },
        { "PMediaDescriptor.flags",                    0x118 },  // uint32; 0x40: the Pool copies and converts it without asking
        { "MMacroCommand.size",                        0x58 },
        // --- cubays.exp.backdrop ---
        { "PTrackViewList.vslot.drawGrid",             160 },
        { "PTrackViewList.vslot.dtor",                 4 },
        { "PTrackViewList.isOverview",                 0x408 },  // bool: the strip above the notes in the Key Editor, set by its builder only
        { "PMidiViewer.vslot.drawGrid",                160 },
        { "PMidiViewer.vslot.dtor",                    4 },
        { "UScrollView.vslot.update",                  17 },
        { "PortDevice.idevice",                        0x88 },
        { "IBitmapFactory.vslot.create",               5 },      // IBitmap* (const double size[2]), device pixels: one reference
        { "IBitmap.vslot.release",                     2 },
        { "IBitmap.vslot.lock",                        4 },      // accessor (int32 mode); 3: to write
        { "IBitmapAccess.vslot.release",               2 },      // ends the lock
        { "IBitmapAccess.vslot.format",                3 },      // 3: B, G, R, A, premultiplied
        { "IBitmapAccess.vslot.row",                   5 },      // uint32* (uint32 y)
        { "GTK::Bitmap.size",                          0x18 },
        { "GTK::Bitmap.vslot.width",                   5 },      // int32, logical pixels
        { "GTK::Bitmap.vslot.height",                  6 },
        // --- cubays.exp.marks ---
        { "PTrackControls.vslot.draw",                 26 },
        { "PTrackControls.entry",                      0x98 },   // PTrackListEntry*, null while the row is made
        { "UView.deviceClient",                        0x10 },   // IDeviceClient sub-object
        { "PortDevice.last",                           0x78 },   // the sub-object PortDevice::dtor takes
        { "IDrawDevice.vslot.line",                    3 },      // void (const double from[2], const double to[2])
        { "IDrawDevice.vslot.setMode",                 11 },     // void (int32): 0 not smoothed
        { "IDrawDevice.vslot.setColor",                12 },     // void (uint32 0xAARRGGBB)
        { "IDrawDevice.vslot.setWidth",                13 },     // void (double)
        { "IDrawDevice.vslot.setStyle",                14 },     // void (const LineStyle*): gPlainLineStyle
        { "IDrawDevice.vslot.save",                    18 },
        { "IDrawDevice.vslot.restore",                 19 },
        // --- cubays.exp.mixdown ---
        { "AudioExportModel.size",                     0x1A0 },
        { "AudioExportModel.references",               0x10 },
        { "AudioExportModel.effects",                  0xB4 },
        { "DoExportParameters.size",                   0x188 },
        { "DoExportParameters.conflicts",              0x68 },   // int32: 0 asks, 1 a free name, 2 replaces
        { "DoExportParameters.handler",                0x70 },   // of ProgressUIHandler
        { "DoExportParameters.progress",               0x78 },   // IProgress*
        { "DoExportParameters.noRealTimeQuestion",     0x81 },
        { "DoExportParameters.start",                  0xC0 },   // double, seconds
        { "DoExportParameters.end",                    0xF0 },
        { "ProgressUIHandler.size",                    0x118 },
        { "ProgressUIHandler.progress",                0x18 },
        { "ProgressUIHandler.handler",                 0x20 },
        { "IProgress.cancelled",                       0x19 },   // in ProgressUIHandler, from .progress on
        { "IProgress.vslot.update",                    1 },      // 0: start(from, end, from)
        { "IProgress.vslot.end",                       2 },
        { "IProgress.vslot.addListener",               3 },
        { "IProgress.vslot.removeListener",            4 },
        { "PAudioExport.size",                         0xD0 },
        { "PAudioExport.exporter",                     0x18 },   // IAudioExporter
        { "IAudioExporter.listener",                   0x8 },    // in PAudioExport, from .exporter on; not owned
        { "IReference.vslot.release",                  2 },
        // --- cubays.exp.commands ---
        { "CommandManager.categories",                 0x58 },   // CmLinkedList of GCommandCategory
        { "GCommandCategory.name",                     0x10 },   // FString, English
        { "GCommandCategory.display",                  0x28 },   // FString: in Cubase's UI language
        { "GCommandCategory.commands",                 0x40 },   // CmLinkedList of GCommand
        { "GCommand.category",                         0x10 },   // FString
        { "GCommand.name",                             0x28 },   // FString
        { "GCommand.vslot.canExecute",                 25 },
        { "GMacroCommand.commands",                    0x98 },   // GCommand**
        { "GMacroCommand.bytes",                       0xA0 },   // uint64: how long that array is, in bytes
        // --- cubays.exp.automation: an automation node is a list of lanes, a lane a list of points ---
        { "IAutomationEx.vslot.lane",                  3 },
        { "MAutomationNode.iautomationEx",             0x118 },
        { "MListNode.vslot.timeFormat",                32 },     // its first int32: 0 the positions in the list are ticks, else seconds
        { "MAutomationTrackEvent.tag",                 0x1B8 },  // int32: the number of the value in its device
        { "MAutomationTrackEvent.curveType",           0x1BC },  // int32: 0 toggle, 1 and 2 the value moves between points, 3 list
        { "MAutomationTrackEvent.writeSession",        0x1D0 },  // not null while Cubase writes the lane
        { "MEvent.vslot.position",                     27 },     // double, in the unit of the list the event is in
        { "MParamEvent.curvePoint",                    0x40 },   // ICurvePoint sub-object
        { "MParamEvent.iface",                         0x50 },   // what createInstance answers for a new point
        { "MMidiEvent.curvePoint",                     0x98 },   // the same of a controller event in a MIDI part
        { "ICurvePoint.curve",                         8 },      // the object for the segment to the next point
        { "ICurvePoint.vslot.setCurve",                4 },
        { "ICurvePoint.vslot.evaluator",               6 },
        { "CurveEvaluator.vslot.type",                 1 },      // int32
        { "ICurvePoint.vslot.getValue",                7 },      // double
        { "ICurvePoint.vslot.setValue",                8 },      // void (double)
        { "ICurvePoint.vslot.isEndPoint",              9 },
        { "ICurvePoint.vslot.setEndPoint",             10 },
        { "RationalBezier.x",                          0x18 },   // float: the control point, 0..1 between the two points
        { "RationalBezier.y",                          0x1C },
        { "RationalBezier.weight",                     0x20 },
        { "RationalBezier.size",                       0x28 },
        { "MInsertParamEventCommand.size",             0x48 },
        { "FNode.vslot.getPath",                       28 },     // bool (FString* out, FNode* from)
        { "BindingValue.vslot.type",                   68 },     // int32: 1 toggle, 3 list
        { "PDeviceNode.vslot.canAutomate",             55 },     // bool (int32 tag)
        { "PDeviceNode.vslot.setAutomationWrite",      76 },     // void (bool on, bool 0): on also switches Read on
        { "PDeviceNode.vslot.automationWrite",         77 },
        { "PDeviceNode.vslot.setAutomationRead",       79 },     // void (bool on, bool 0): off also switches Write off
        { "PDeviceNode.vslot.automationRead",          80 },
        { "MAutomationRecorder.flags",                 0x154 },
        { "MAutomationRecorder.flag.virginTerritory",  0x200 },
        // cubays.exp.history
        { "GFilteredUndoManager.source",               0x68 },   // from its IUndoManager: the GUndoManager behind it, the object itself
        { "GFilteredUndoManager.filter",               0x70 },   // from its IUndoManager
        { "PDeviceNode.vslot.getName",                 43 },     // FString&: the first half of a title in the MixConsole History
        { "PDeviceNode.vslot.getValueName",            53 },     // bool (int32 tag, FString& out, int32 longest): the second half
        { "GDeviceActionFilter.vslot.accepts",         1 },
        { "VstHistoryValueState.vslot.getValue",       8 },      // the value as it was: a variant
        { "VstHistoryVariant.type",                    0x00 },   // uint16
        { "VstHistoryVariant.number",                  0x08 },   // double
        { "VstHistoryVariant.type.number",             2 },
        { "MCommand.actionTarget",                     0x10 },   // the IActionTarget sub-object GAction.targets holds
        { "MCommand.vslot.collect",                    29 },     // void (CmContainer* lists, CmContainer* events)
        { "MCommand.event",                            0x28 },   // with MCommand::collectOne or MInsertTrackCommand::collect in that slot
        { "MCommand.list",                             0x30 },
        { "MMoveTrackBeforeOrAfterCommand.event",      0x28 },
        { "MMoveTrackBeforeOrAfterCommand.list",       0x30 },   // the one the track is not in now
        { "MMoveCommand.event",                        0x28 },
        { "MMoveCommand.from",                         0x30 },   // the lists; Undo and Redo leave them as they are
        { "MMoveCommand.to",                           0x38 },
        { "MSizeCommand.event",                        0x50 },
        { "MSizeCommand.list",                         0x58 },
        { "MRemoveMultipleCommand.events",             0x28 },   // CmLinkedList, in the command
        { "MRemoveMultipleCommand.list",               0x50 },
        { "MRenameCommand.name",                       0x38 },   // FString: the name the event does not have now
        { "MTrackVariation.list",                      0x28 },   // MListNode* with the parts of this version
        { "BindingValue.vslot.toText",                 65 },     // void (FString& out)
        { "BindingValue.flags",                        0x20 },
        { "BindingValue.flag.difference",              0x20000 },   // a trim value: the text says how far it moves another one
        { "VSTVolumeValue.vslot.law",                  81 },     // int32: which fader law
        { "VSTVolumeValue.digits",                     0x60 },   // int32
        // --- cubays.exp.audio ---
        { "IProjectObject.vslot.getOffset",            26 },     // double (ctx): seconds into the clip, at the event's stretch
        { "IProjectObject.vslot.setOffset",            27 },
        { "MAudioEvent.vslot.clone",                   25 },
        { "MAudioPartEvent.vslot.clone",               25 },
        { "MAudioEvent.vslot.getClip",                 70 },     // PAudioClip*, borrowed
        { "MAudioEvent.iaudioEvent2",                  0x40 },   // IAudioEvent2 sub-object
        { "MAudioEvent.volumeCurve",                   0x50 },   // a list of points, null: none drawn
        { "IAudioEvent2.vslot.getName",                5 },      // const char16_t*: the event's own, null or "" when it has none
        { "IAudioEvent2.vslot.setName",                6 },      // int32 (ctx, const char16_t*, edit)
        { "IAudioEvent2.vslot.getVolume",              7 },      // float, linear
        { "IAudioEvent2.vslot.setVolume",              8 },      // int32 (ctx, float, edit)
        { "IAudioEvent2.vslot.getFadeIn",              9 },      // double (ctx): seconds
        { "IAudioEvent2.vslot.setFadeIn",              10 },     // int32 (ctx, double, edit)
        { "IAudioEvent2.vslot.getFadeOut",             11 },
        { "IAudioEvent2.vslot.setFadeOut",             12 },
        { "IAudioEvent2.vslot.getNext",                13 },     // IAudioEvent2* it is crossfaded with at its end, borrowed
        { "IAudioEvent2.vslot.getPrevious",            14 },
        { "IAudioEvent2.vslot.setCrossfade",           15 },
        { "PAudioClip.vslot.getName",                  26 },     // FString&
        { "PAudioClip.vslot.timeFormat",               32 },     // its first int32: 0 the clip is in Musical Mode
        { "PAudioClip.vslot.getPath",                  51 },     // FNPath*, borrowed
        { "PAudioClip.vslot.getFrames",                67 },     // int64
        { "PAudioClip.vslot.getSampleRate",            68 },     // float
        { "PAudioClip.iaudioClip",                     0x198 },  // IAudioClip sub-object
        { "IAudioClip.vslot.getTempo",                 6 },      // double, 0: none
        { "MSplitCommand.size",                        0x108 },
        { "MSizeStartCommand.size",                    0x60 },
        { "PAudioPitchCommand.size",                   0x40 },   // the stretch and the snap point command too
        { "MGridBaseTempoCommand.size",                0x40 },
        { "PAudioSignatureCommand.size",               0x38 },
        { "PAudioBeatsCommand.size",                   0x38 },
        { "MInterpolator.vslot.add",                   25 },
        { "MInterpolator.iface",                       0x10 },   // IInterpolator sub-object
        { "MInterpolator.frame",                       0x18 },   // four doubles: the first and the last x, the lowest and the highest y
        { "MInterpolator.points",                      0x38 },   // begin and end
        { "MInterpolatorPoint.size",                   0x20 },   // x at +0x10, y at +0x18
        { "IInterpolator.vslot.prepare",               9 },      // after the points or the frame were changed
        { "MLinearInterpolator.size",                  0x58 },
        { "MSpline.size",                              0x78 },   // MFramedSpline and MConstrainedSpline
        { "MAudioEvent.fadeIn",                        0x90 },   // MFade*, null: none
        { "MAudioEvent.fadeOut",                       0x98 },
        { "MFade.curve",                               0x10 },   // MInterpolator*, its x as long as the fade
        { "MFadeCurveCommand.size",                    0x40 },
        { "MVolumeCurveCommand.size",                  0x40 },
        { "VolumeCurveEvent.curvePoint",               0x40 },   // ICurvePoint sub-object
        { "VolumeCurvePoint.gain",                     0x18 },   // double in that one, 0.001 to 15.85
        { "MEvent.flags",                              0x30 },
        { "CommandQueue.iface",                        0x28 },   // ICommandQueue sub-object
        { "CommandQueue.job",                          0x38 },   // the one that runs, null: none
        { "CommandQueue.waiting",                      0x58 },   // int64
        { "CommandQueue.worker",                       0xB0 },
        { "CommandWorker.state",                       0x50 },   // int32 of the last job: 3 a command of it failed, 4 done
        { "ICommandQueue.vslot.add",                   1 },
        { "ProcessItem.size",                          0x40 },
        { "ProcessItems.size",                         0x68 },
        { "ProcessItems.reference",                    0x60 },   // IReference sub-object, its reference count
        { "ProcessHistoryView.size",                   0x120 },
        { "ProcessHistoryView.reference",              0x118 },
        { "ProcessHistoryView.vslot.show",             6 },
        { "ProcessHistory.iface",                      0x18 },   // IHistory sub-object
        { "IProcessHistory.vslot.count",               1 },
        { "IProcessHistory.vslot.isActive",            2 },      // false: bypassed
        { "IProcessHistory.vslot.at",                  7 },
        { "PAudioProcessCommand.vslot.name",           34 },     // const char16_t*, in Cubase's UI language
        { "PAudioProcessCommand.vslot.start",          36 },     // int64: samples of the clip
        { "PAudioProcessCommand.vslot.length",         37 },
        { "ProcessSlot.size",                          0x260 },  // one process of a job: FString, FString, FUID, two FMemoryStream, PAudioProcess*
        { "ProcessSlot.text",                          0x18 },
        { "ProcessSlot.id",                            0x30 },
        { "ProcessSlot.data",                          0x50 },
        { "ProcessSlot.process",                       0x258 },
        { "PAudioProcess.vslot.setRange",              29 },
        { "PAudioProcess.vslot.canRun",                33 },
        { "PGain.factor",                              0x250 },  // double
        { "PNormalize.loudness",                       0x250 },  // int16: 0 to a peak, 1 to a loudness
        { "PNormalize.peak",                           0x258 },  // double, 1 is 0 dB
        { "PNormalize.lufs",                           0x260 },  // float
        { "PChannelProcess.mode",                      0x250 },  // int32 of PInvertPhase and PStereoProcess: as their menus count
        { "PFadeProcess.holder",                       0x250 },  // of PEnvelope too: the holder of its MInterpolator
        { "PFadeProcess.curve",                        0x260 },
        { "PResample.rate",                            0x250 },  // float
        { "PTimeStretchProcess.factor",                0x250 },  // double: the new length by the old one
        { "PTimeStretchProcess.algorithm",             0x258 },
        { "PTimebanditPitchProcess.semitones",         0x258 },  // int32, the first of 15 voices
        { "PTimebanditPitchProcess.cents",             0x294 },
        { "PTimebanditPitchProcess.algorithm",         0x318 },
        { "FPresetList.vslot.count",                   29 },
        { "FPresetList.vslot.name",                    30 },
        { "FPresetList.vslot.at",                      31 },
        { "IStretchAlgorithm.vslot.isSame",            7 },      // bool (another one): a process holds a copy
        { "PAudioClip.vslot.getChannels",              85 },     // int32
        { "PAudioClip.processes",                      0x1B0 },  // PAudioEditHistory*
        { "MAudioClipReplaceCommand.size",             0xA8 },
        { "MCommand.flags",                            0x20 },   // uint16; 0x80: Cubase sets it on a replaced clip
        // --- cubays.exp.sampler: IVstSampler, an interface of the edit controller in "Sampler Track.dll" ---
        { "IVstSampler.vslot.load",                    4 },      // int32 (const char16_t* path): 0 done
        { "IVstSampler.vslot.getPath",                 5 },      // const char16_t*: "" without a sound
        { "IVstSampler.vslot.isFileThere",             7 },      // int32: 0 it is missing
        { "CompHost.blockFrames",                      0x68 },   // int32, of what Effect.compHost points at: ProcessData.numSamples of the last call
        { "CompHost.sampleRate",                       0x130 },  // double, as it was set up
        // --- cubays.exp.time ---
        { "MTimeAction.vslot.act",                     2 },
        { "MTimeAction.preparer",                      0x08 },   // MCommandPreparer*
        { "MTimeAction.start",                         0x10 },   // double, seconds
        { "MTimeAction.length",                        0x18 },
        { "MTimeAction.checkOnly",                     0x20 },   // uint8
        { "MTimeAction.allVersions",                   0x21 },   // uint8: every track version, not only the active one
        { "MTimeAction.filter",                        0x28 },   // MEventFilter*, null: every track. Its slot 1 is asked: bool (MEvent*)
        { "MTimeAction.answer",                        0x30 },   // uint8: of the last act; 0 ended the visit
        { "MTimeAction.global",                        0x38 },   // uint8: the tempo track moves along, linear tracks follow it
        { "MTimeAction.last",                          0x40 },
        { "IProjectEdit.vslot.createTransfer",         9 },
        { "IProjectEdit.vslot.insertTransfer",         10 },
        { "MContext.size",                             0xE0 },
        { "MTransferMatrix.size",                      0x178 },
        { "MTransferMatrix.range",                     0xE8 },   // where it was taken from, and where it goes
        { "MEditMethods.vslot.glue",                   22 },
        { "MEditMethods.vslot.createTransfer",         29 },
        { "MEditMethods.vslot.insertTransfer",         30 },
        { "MProjectLengthCommand.root",                0x28 },   // MRoot*
        { "MProjectLengthCommand.length",              0x30 },   // double, seconds: the one the project does not have now
        // --- cubays.exp.global ---
        { "IProject.vslot.getMarkerTrack",             12 },     // IMarkerTrack* of the active one, borrowed
        { "ITempoObject.vslot.getType",                5 },      // int32
        { "ITempoObject.vslot.setType",                6 },      // int32 (ctx, int, edit)
        { "ITempoTrack.vslot.setFixed",                9 },      // void (bool)
        { "MTempoEvent.itempoObject",                  0x40 },
        { "MTimeSignatureEvent.isignatureObject",      0x40 },
        { "MMarkerEvent.imarker",                      0x40 },   // of cycle markers too
        { "IMarker.vslot.getNumber",                   3 },      // int32 ()
        { "IMarker.vslot.setNumber",                   4 },      // int32 (ctx, int, edit)
        { "MChordEvent.ichord",                        0x108 },  // IChordEvent sub-object
        { "IChordEvent.vslot.getStructure",            3 },      // int16: the lower 11 bits are the notes above the root
        { "IChordEvent.vslot.getKeyNote",              4 },      // int16: the note, with or without an octave
        { "IChordEvent.vslot.getBassNote",             5 },
        { "IChordEvent.vslot.getName",                 7 },      // void (char16_t[128])
        { "IChordEvent.vslot.setStructure",            9 },      // no edit argument: only on an event that is in no project yet
        { "IChordEvent.vslot.setKeyNote",              10 },
        { "IChordEvent.vslot.setBassNote",             11 },
        { "MChordTrackEvent.flags",                    0x1C0 },
        { "MChordTrackEvent.flag.autoScales",          1 },
        { "MChordTrackEvent.flag.autoVoicings",        4 },
        { "IChordFollower.vslot.getParam",             3 },      // PChordTrackParam*, borrowed
        { "PChordTrackParam.mode",                     0x10 },   // int16
        { "PChordTrackParam.flags",                    0x78 },   // uint16
        { "PChordTrackParam.flag.follows",             4 },
        { "MPlayRangeTrackEvent.chains",               0x1B0 },  // a list of MPlayOrderList
        { "MPlayRangeTrackEvent.activeChain",          0x1D8 },
        { "MPlayOrderList.vslot.count",                25 },
        { "MPlayOrderList.vslot.at",                   33 },
        { "MPlayOrderList.name",                       0x28 },   // FString
        { "MPlayRangeListItem.section",                0x10 },   // MPlayRangeEvent*
        { "MPlayRangeListItem.repeats",                0x18 },   // int32: whole passes
        { "MPlayRangeListItem.fraction",               0x20 },   // double: of one more pass
        { "MEventController.icontroller",              0x10 },   // IController sub-object
        // cubays.exp.expression
        { "MMidiEvent.number",                           0x62 },     // int16: the controller
        { "MNoteChangeEvent.typeId",                     0xA4 },     // int32: the VST3 NoteExpressionTypeID
        { "MMidiNote.vslot.releaseLength",               52 },
        { "MMidiTrack.channel",                          0x444 },    // int16, below 0: any
        { "INoteExpressionInfo.vslot.count",             3 },
        { "INoteExpressionInfo.vslot.info",              4 },
        { "MInsertCommand.size",                         0x38 },
        { "MRemoveCommand.size",                         0x38 },
        { "MSetNodeCommand.size",                        0x40 },
        { "MSizeCommand.size",                           0x60 },
        { "MSizeCommand.fields",                         0x20 },     // uint16: which of its values count; bit 0: it can be undone
        { "MSizeCommand.fields.release",                 0x10 },
        { "ExpressionMapPool.maps",                      0x10 },     // CmArray
        { "ExpressionMap.name",                          0x10 },     // FString
        { "ExpressionMap.articulations",                 0x30 },     // CmArray of USlotVisuals
        { "ExpressionMap.slots",                         0x58 },     // CmArray of PSoundSlot
        { "ExpressionMap.groups",                        0xA8 },     // std::vector of ExpressionMapTechniqueGroup
        { "ExpressionMapTechniqueGroup.size",            0x50 },
        { "ExpressionMapTechniqueGroup.name",            0x10 },     // std::string
        { "USlotVisuals.display",                        0x10 },     // int16: 0 symbol, 1 text
        { "USlotVisuals.direction",                      0x12 },     // int16: 0 attribute, 1 direction
        { "USlotVisuals.text",                           0x28 },     // FString
        { "USlotVisuals.description",                    0x68 },     // FString
        { "USlotVisuals.group",                          0x90 },     // int16
        { "PSoundSlot.name",                             0x20 },     // FString
        { "PSoundSlot.color",                            0x48 },     // int16
        { "PSoundSlot.kind",                             0x4A },     // int16: 0 base, 1 add-on
        { "PSoundSlot.output",                           0x50 },     // PSlotMidiAction*
        { "PSoundSlot.remote",                           0x58 },     // PSlotThruTrigger*
        { "PSoundSlot.articulations",                    0x60 },     // std::vector<int32>
        { "PSlotThruTrigger.key",                        0x10 },     // int16, -1: none
        { "PSlotThruTrigger.mode",                       0x14 },     // int32: 0 a key, else a program number
        { "PSlotMidiAction.notes",                       0x18 },     // CmArray of PSlotNoteChanger
        { "PSlotMidiAction.messages",                    0x40 },     // CmArray of POutputEvent
        { "PSlotNoteChanger.channel",                    0x10 },     // int16, -1: as it is
        { "PSlotNoteChanger.velocity",                   0x18 },     // double, a factor
        { "PSlotNoteChanger.length",                     0x20 },     // double, a factor
        { "PSlotNoteChanger.minVelocity",                0x28 },     // int16, as the ones below
        { "PSlotNoteChanger.maxVelocity",                0x2A },
        { "PSlotNoteChanger.transpose",                  0x2C },
        { "PSlotNoteChanger.minPitch",                   0x2E },
        { "PSlotNoteChanger.maxPitch",                   0x30 },
        { "POutputEvent.status",                         0x10 },     // byte, then the two data bytes
        { "MEvent.attributes",                           0x28 },
        { "MEvent.vslot.setPosition",                    26 },       // void (double), in the unit of the list
        { "MAddData.size",                               0x40 },     // MRemoveData too
        { "MReplaceData.size",                           0x48 },
        { "MScoreEvent.size",                            0xB0 },
        { "MScoreEvent.sort.text",                       3 },
        { "MScoreEvent.sort.symbol",                     0x18 },
        { "ScTextAttrib.size",                           0xB0 },
        { "MExpressionMapAddToPoolCommand.size",         0x38 },
        { "MExpressionMapAddToPoolCommand.root",         0x28 },
        { "MExpressionMapAddToPoolCommand.map",          0x30 },     // one reference
        // --- cubays.exp.plugins, cubays.exp.chain: the channel strip, the EQ and the Pre section of a channel ---
        { "VSTChannel.strips",                         0x1628 }, // ASlotFolder* "Strips"
        { "VSTChannel.meterSides",                     0xEC0 },  // CmArray of FloatValue: the level of each side
        { "VSTChannel.meterHolds",                     0xEE8 },  // the held peak of each side
        { "VSTChannel.meterLevel",                     0x10B0 }, // FloatValue: the louder side
        { "VSTChannel.meterHold",                      0x1118 },
        { "VSTChannel.meterMax",                       0xCD8 },  // FloatValue "peak": the highest since the reset
        { "VSTChannel.meterClip",                      0xD40 },  // Binding::Value "clip": 1 above 0 dB
        { "VSTChannel.meterFall",                      0xCD0 },  // float, 1/s: ln 10 is a fall of 20 dB a second
        { "VSTChannel.engine",                         0x15A0 },
        { "VSTChannel.type",                           0x5C8 },  // int32: 7 an output channel
        { "EngineChannel.meterPosition",               0x1E4 },  // 1 input, 2 post fader, 3 post panner
        { "VSTChannel.vslot.updateMeters",             132 },
        { "VSTChannel.vslot.resetMeters",              134 },
        { "CmArray.vslot.count",                       26 },
        { "FloatValue.vslot.get",                      70 },
        { "VstCtrlInternalEffect.changesWrite",        0x5FC },  // int32: ends of the ring of values that wait for the processor
        { "VstCtrlInternalEffect.changesRead",         0x600 },
        { "SlotKind.eq",                               4 },      // the order of the names in 0x2053590
        { "SlotKind.gate",                             5 },
        { "SlotKind.compressor",                       6 },
        { "SlotKind.limiter",                          7 },
        { "SlotKind.saturator",                        8 },
        { "SlotKind.tools",                            9 },
        { "PluginComponent.vslot.name",                0 },      // { const wchar_t*, size_t }* (its own memory for the answer); so do vendor and subCategories
        { "PluginComponent.vslot.classId",             2 },      // const FUID*
        { "PluginComponent.vslot.vendor",              4 },
        { "PluginComponent.vslot.subCategories",       14 },     // "Channel Compressor"
        { "VstOpBus.vslot.number",                     54 },     // int32 (): what VSTBusCollection::find takes
        // --- cubays.exp.pattern (sizes and functions above) ---
        { "PatternEditorModelSequencer.model",         0x10 },   // PatternEditorModel*
        { "PatternEditorModel.mode",                   0x04 },   // int32: 0 drum, 1 melodic, 2 melodic and polyphonic
        { "Pattern.name",                              0x78 },   // FString
        { "Pattern.swing",                             0x70 },   // double, of its automation; so is the direction
        { "Pattern.nrOfSteps",                         0x90 },
        { "Pattern.stepResolution",                    0x94 },   // int32, for stepResToPPQ
        { "Pattern.stepResolution.fit",                0x12 },   // of a lane: its steps share the length of the pattern
        { "Pattern.direction",                         0x68 },   // int32: 0 forward, 1 backward, 2 alternating
        { "StepLane.swing",                            0x20 },
        { "StepLane.offset",                           0x28 },   // double, 1: a quarter of a step
        { "StepLane.stepResolution",                   0x30 },
        { "StepLane.direction",                        0x34 },
        { "PatternStep.velocity",                      0x08 },   // double
        { "PatternStep.velocityVariance",              0x10 },   // double, 0.5: none
        { "PatternStep.offset",                        0x18 },   // double, as that of the lane
        { "PatternStep.probability",                   0x20 },   // double
        { "PatternStep.repeats",                       0x28 },   // int32
        { "PatternStep.gate",                          0x30 },   // double
        { "PatternStep.tieLength",                     0x38 },   // int32, below 2: none
        { "PatternStep.tieIndex",                      0x3C },
        { "PatternLaneMeta.nameSource",                0x04 },   // int32: 0 automatic, 1 drum map, 2 pitch, 3 pad, 4 the user's
        { "PatternLaneMeta.name",                      0x08 },   // FString, the user's
        { "PatternLaneMeta.solo",                      0x20 },
        { "PatternLaneMeta.mute",                      0x21 },
        { "AutoCCLane.meta",                           0x18 },   // int32: for getAutoMeta, getCCMeta
        { "PatternAutoMeta.name",                      0x20 },   // FString
        { "PatternCcMeta.number",                      0 },      // int32
        { "PatternCcMeta.name",                        0x08 },   // FString
        { "PDrumMapEntry.name",                        0x18 },   // FString
        { "GmDrum.size",                               0x58 },
        { "GmDrum.name",                               0x08 },
        { "IVstDrumMachine.vslot.padName",             4 },      // int32 (int32 pitch, char16_t (&)[128])
        // --- cubays.exp.modifiers ---
        { "MMidiTrack.vslot.midiChannel",              51 },
        { "PMidiChannel.sends",                        0x2BE8 }, // PMidiEffectBase*[8]; of a stack: the modifiers of its layers
        { "RationalValue.vslot.numerator",             72 },     // int32
        { "RationalValue.vslot.denominator",           73 },
        { "FloatValue.vslot.editFloat",                73 },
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

uintptr_t resolveOne(const std::string& name, const Def& d, const logic::Found& hits, bool exactBuild)
{
    const auto& img = hooks::host();
    uintptr_t at = 0;
    if (!d.sig.empty()) {
        if (hits.count == 1) at = (uintptr_t)hits.first + d.adjust;
        else CU_LOGW("sym %s: signature matched %zu times", name.c_str(), hits.count);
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

    // One walk for all: at about 35 ms each, a hooks::scan per symbol held up the start of Cubase by half a minute.
    std::vector<std::string> sigs;
    for (auto& [name, d] : g_map.symbols) sigs.push_back(d.sig);
    const std::vector<logic::Found> found = logic::findAll((const uint8_t*)img.textBegin, (const uint8_t*)img.textEnd, sigs);

    size_t ok = 0, drift = 0, next = 0;
    for (auto& [name, d] : g_map.symbols) {
        uintptr_t a = resolveOne(name, d, found[next++], exact);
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
